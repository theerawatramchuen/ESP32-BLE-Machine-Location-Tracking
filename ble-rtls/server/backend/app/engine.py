"""Location engine + alert evaluator.  Run:  python -m app.engine

Loops:
  * every LOC_EVAL_PERIOD_S : zone evaluation for all active tags (handoff §6)
  * every 30 s              : gateway offline + missing-tag alerts (§7, §11)
  * every 1 h               : battery SoC / days-remaining estimates (§7 worklist)
"""
from __future__ import annotations

import asyncio
import logging
from datetime import datetime, timedelta, timezone

from . import battery
from .config import Settings, settings
from .db import create_pool, raise_alert, resolve_alerts_except
from .location import (GATEWAY_FAULT, MISSING, Obs, Params, TagLoc, step)

log = logging.getLogger("engine")


def params_from(s: Settings, interval_s: int = 120) -> Params:
    return Params(method=s.loc_method, window_s=s.loc_window_s, confirm_windows=s.loc_confirm_windows,
                  hysteresis_db=s.loc_hysteresis_db, uncertain_margin_db=s.loc_uncertain_margin_db,
                  min_gateways=s.loc_min_gateways, min_packets=s.loc_min_packets,
                  rssi_floor=s.loc_rssi_floor, top_n=s.loc_top_n, missing_after_s=s.missing_after_s,
                  tag_interval_s=interval_s)


class Engine:
    def __init__(self, pool, s: Settings = settings):
        self.pool = pool
        self.s = s
        self.state: dict[str, TagLoc] = {}

    async def load_state(self) -> None:
        async with self.pool.acquire() as c:
            rows = await c.fetch("SELECT * FROM location_state")
        for r in rows:
            self.state[r["tag_id"]] = TagLoc(
                tag_id=r["tag_id"], zone_id=r["zone_id"], floor_id=r["floor_id"], state=r["state"],
                confidence=r["confidence"], candidate_zone=r["candidate_zone"],
                candidate_count=r["candidate_count"], n_gateways=r["n_gateways"], margin_db=r["margin_db"],
                last_seen=r["last_seen"], since=r["since"], usual_gateways=list(r["usual_gateways"] or []),
                top=r["top"] or [])
        log.info("loaded %d tag states", len(self.state))

    async def offline_gateways(self, c, now: datetime) -> set[str]:
        rows = await c.fetch(
            "SELECT id FROM gateways WHERE enabled AND (status = 'OFFLINE' OR last_heartbeat IS NULL "
            "OR last_heartbeat < $1)", now - timedelta(seconds=self.s.gateway_offline_s))
        return {r["id"] for r in rows}

    # ------------------------------------------------------------------ location
    async def evaluate(self) -> None:
        now = datetime.now(timezone.utc)
        async with self.pool.acquire() as c:
            gws = await c.fetch("SELECT g.id, g.zone_id, z.floor_id FROM gateways g "
                                "JOIN zones z ON z.id = g.zone_id WHERE g.enabled")
            gw_zone = {g["id"]: g["zone_id"] for g in gws}
            zone_floor = {r["id"]: r["floor_id"] for r in await c.fetch("SELECT id, floor_id FROM zones")}
            fps: dict[str, dict[str, float]] = {}
            if self.s.loc_method == "fingerprint":
                for r in await c.fetch("SELECT zone_id, gateway_id, mean_rssi FROM zone_fingerprints"):
                    fps.setdefault(r["zone_id"], {})[r["gateway_id"]] = r["mean_rssi"]
            tags = await c.fetch(
                "SELECT t.id, t.interval_s, t.last_seen, m.machine_id FROM tags t "
                "LEFT JOIN tag_machine_map m ON m.tag_id = t.id AND m.valid_to IS NULL "
                "WHERE t.active AND t.key IS NOT NULL")
            rows = await c.fetch(
                """SELECT tag_id, gateway_id,
                          percentile_cont(0.5) WITHIN GROUP (ORDER BY rssi_med) AS med,
                          sum(n)::int AS pkts, count(DISTINCT counter)::int AS reports, max(time) AS last
                   FROM rssi_samples WHERE time > $1
                   GROUP BY tag_id, gateway_id""",
                now - timedelta(seconds=self.s.loc_window_s))
            offline = await self.offline_gateways(c, now)

        obs: dict[str, list[Obs]] = {}
        for r in rows:
            obs.setdefault(r["tag_id"], []).append(
                Obs(r["gateway_id"], float(r["med"]), r["pkts"], r["reports"], r["last"]))

        upserts, events = [], []
        for t in tags:
            tid = t["id"]
            prev = self.state.get(tid) or TagLoc(tag_id=tid)
            p = params_from(self.s, t["interval_s"])
            new, ev = step(prev, obs.get(tid, []), gw_zone, zone_floor, now, p, t["last_seen"], offline,
                           fps or None)
            self.state[tid] = new
            upserts.append((tid, new.zone_id, new.floor_id, new.state, new.confidence, new.candidate_zone,
                            new.candidate_count, new.n_gateways, new.margin_db, new.last_seen, new.since,
                            new.usual_gateways, new.top))
            if ev:
                events.append((now, tid, t["machine_id"], ev.event_type, ev.from_zone, ev.to_zone,
                               ev.confidence, ev.detail))
                log.info("%s tag=%s machine=%s %s -> %s (conf %d)", ev.event_type, tid, t["machine_id"],
                         ev.from_zone, ev.to_zone, ev.confidence)

        async with self.pool.acquire() as c:
            async with c.transaction():
                await c.executemany(
                    """INSERT INTO location_state (tag_id, zone_id, floor_id, state, confidence, candidate_zone,
                           candidate_count, n_gateways, margin_db, last_seen, since, usual_gateways, top, updated_at)
                       VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11,$12,$13, now())
                       ON CONFLICT (tag_id) DO UPDATE SET zone_id=EXCLUDED.zone_id, floor_id=EXCLUDED.floor_id,
                         state=EXCLUDED.state, confidence=EXCLUDED.confidence,
                         candidate_zone=EXCLUDED.candidate_zone, candidate_count=EXCLUDED.candidate_count,
                         n_gateways=EXCLUDED.n_gateways, margin_db=EXCLUDED.margin_db,
                         last_seen=EXCLUDED.last_seen, since=EXCLUDED.since,
                         usual_gateways=EXCLUDED.usual_gateways, top=EXCLUDED.top, updated_at=now()""",
                    upserts)
                if events:
                    await c.executemany(
                        """INSERT INTO location_events (time, tag_id, machine_id, event_type, from_zone, to_zone,
                               confidence, detail) VALUES ($1,$2,$3,$4,$5,$6,$7,$8)""", events)
        log.info("evaluated %d tags, %d events", len(upserts), len(events))

    # ------------------------------------------------------------------ alerts
    async def check_alerts(self) -> None:
        now = datetime.now(timezone.utc)
        s = self.s
        async with self.pool.acquire() as c:
            offline = await self.offline_gateways(c, now)
            await c.execute("UPDATE gateways SET status='OFFLINE' WHERE id = ANY($1::text[]) AND status <> 'OFFLINE' "
                            "AND last_heartbeat IS NOT NULL", list(offline))
            gw_rows = await c.fetch("SELECT id, last_heartbeat FROM gateways WHERE id = ANY($1::text[]) "
                                    "AND last_heartbeat IS NOT NULL", list(offline))
            active_gw = []
            for g in gw_rows:   # never-seen gateways are not alerted (not installed yet)
                active_gw.append(g["id"])
                await raise_alert(c, "GATEWAY_OFFLINE", "critical", "gateway", g["id"],
                                  f"Gateway {g['id']} offline since {g['last_heartbeat']:%Y-%m-%d %H:%M} UTC",
                                  {"last_heartbeat": g["last_heartbeat"].isoformat()})
            await resolve_alerts_except(c, "GATEWAY_OFFLINE", active_gw)

            # missing tags (no packet >= MISSING_AFTER_S), independent of the location loop cadence
            rows = await c.fetch(
                """SELECT t.id, t.last_seen, m.machine_id, ls.usual_gateways FROM tags t
                   LEFT JOIN tag_machine_map m ON m.tag_id = t.id AND m.valid_to IS NULL
                   LEFT JOIN location_state ls ON ls.tag_id = t.id
                   WHERE t.active AND t.key IS NOT NULL AND t.last_seen IS NOT NULL AND t.last_seen < $1""",
                now - timedelta(seconds=s.missing_after_s))
            missing = []
            for r in rows:
                usual = [g for g in (r["usual_gateways"] or [])]
                fault = bool(usual) and all(g in offline for g in usual)
                missing.append(r["id"])
                mins = int((now - r["last_seen"]).total_seconds() // 60)
                if fault:
                    msg = f"Tag {r['id']} not heard for {mins} min – its gateways are offline (GATEWAY_FAULT)"
                    sev = "warning"
                else:
                    msg = f"Tag {r['id']} missing: no packet for {mins} min"
                    sev = "critical"
                await raise_alert(c, "MISSING_TAG", sev, "tag", r["id"], msg,
                                  {"last_seen": r["last_seen"].isoformat(), "gateway_fault": fault},
                                  r["machine_id"])
                st = self.state.get(r["id"])
                if st and st.state not in (MISSING, GATEWAY_FAULT):
                    st.state = GATEWAY_FAULT if fault else MISSING
                    await c.execute("UPDATE location_state SET state=$2, confidence=0, updated_at=now() "
                                    "WHERE tag_id=$1", r["id"], st.state)
            await resolve_alerts_except(c, "MISSING_TAG", missing)

            # low battery (flag, voltage or days remaining)
            rows = await c.fetch(
                """SELECT t.id, t.last_battery_mv, t.last_flags, t.battery_pct, t.battery_days_left,
                          m.machine_id FROM tags t
                   LEFT JOIN tag_machine_map m ON m.tag_id = t.id AND m.valid_to IS NULL
                   WHERE t.active AND t.last_battery_mv IS NOT NULL""")
            low = []
            for r in rows:
                mv, days = r["last_battery_mv"], r["battery_days_left"]
                flags = r["last_flags"] or 0
                is_low = mv <= s.low_batt_mv or (flags & 0x03) or (days is not None and days < s.low_batt_days)
                if not is_low:
                    continue
                crit = mv <= s.crit_batt_mv or (flags & 0x02)
                low.append(r["id"])
                d = f"{days:.0f}" if days is not None else "?"
                await raise_alert(c, "LOW_BATTERY", "critical" if crit else "warning", "tag", r["id"],
                                  f"Tag {r['id']} battery {mv} mV (~{d} days remaining)",
                                  {"mv": mv, "pct": r["battery_pct"], "days_left": days}, r["machine_id"])
            await resolve_alerts_except(c, "LOW_BATTERY", low)

            # security alerts auto-close after N hours without recurrence
            await c.execute(
                "UPDATE alerts SET resolved_at = now() WHERE type IN ('TAMPER','REPLAY') AND resolved_at IS NULL "
                "AND updated_at < $1", now - timedelta(hours=s.security_alert_autoclose_h))

    # ------------------------------------------------------------------ battery estimates
    async def battery_estimates(self) -> None:
        s = self.s
        now = datetime.now(timezone.utc)
        async with self.pool.acquire() as c:
            tags = await c.fetch("SELECT id, last_battery_mv, capacity_mah, interval_s FROM tags "
                                 "WHERE active AND last_battery_mv IS NOT NULL")
            pts = await c.fetch(
                """SELECT tag_id, to_timestamp(floor(extract(epoch FROM time) / 21600) * 21600) AS b,
                          avg(mv) AS mv
                   FROM battery_readings WHERE time > $1 GROUP BY 1, 2 ORDER BY 1, 2""",
                now - timedelta(days=30))
            # only use readings since the last battery swap / charge
            swaps = {r["tag_id"]: r["t"] for r in await c.fetch(
                "SELECT tag_id, max(time) AS t FROM maintenance_log WHERE action IN ('BATTERY_SWAP','CHARGE') "
                "GROUP BY tag_id")}
            series: dict[str, list] = {}
            for r in pts:
                if r["tag_id"] in swaps and r["b"] < swaps[r["tag_id"]]:
                    continue
                pct = battery.mv_to_pct(float(r["mv"]))
                if pct is not None:
                    series.setdefault(r["tag_id"], []).append((r["b"], pct))
            upd = []
            for t in tags:
                pct, days, method = battery.estimate(
                    t["last_battery_mv"], series.get(t["id"], []), t["capacity_mah"], t["interval_s"],
                    s.model_sleep_ua, s.model_wake_mc, s.model_self_discharge_pct_month, s.model_usable_fraction)
                upd.append((t["id"], pct, days, method, now))
            await c.executemany("UPDATE tags SET battery_pct=$2, battery_days_left=$3, battery_method=$4, "
                                "battery_est_at=$5 WHERE id=$1", upd)
        log.info("battery estimates updated for %d tags", len(upd))


async def _loop(name: str, period: float, fn) -> None:
    while True:
        t0 = asyncio.get_running_loop().time()
        try:
            await fn()
        except Exception:   # noqa: BLE001
            log.exception("%s failed", name)
        await asyncio.sleep(max(1.0, period - (asyncio.get_running_loop().time() - t0)))


async def main() -> None:
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(name)s: %(message)s")
    pool = await create_pool(max_size=4)
    eng = Engine(pool)
    await eng.load_state()
    await asyncio.gather(
        _loop("evaluate", settings.loc_eval_period_s, eng.evaluate),
        _loop("alerts", 30, eng.check_alerts),
        _loop("battery", 3600, eng.battery_estimates),
    )


if __name__ == "__main__":
    asyncio.run(main())
