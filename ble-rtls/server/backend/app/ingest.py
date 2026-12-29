"""MQTT ingest worker: gateway batches -> verified RSSI samples, battery readings, health.

Run:  python -m app.ingest
Topics: rtls/<site>/gw/<gw_id>/tags  and  rtls/<site>/gw/<gw_id>/status
"""
from __future__ import annotations

import asyncio
import json
import logging
import ssl
import time
from dataclasses import dataclass, field
from datetime import datetime, timezone

from . import payload
from .config import Settings, settings
from .db import create_pool, raise_alert

log = logging.getLogger("ingest")


# ----------------------------------------------------------------------------- pure processing

@dataclass
class TagInfo:
    key: bytes | None
    active: bool = True
    max_counter: int | None = None
    max_counter_seen: float = 0.0          # epoch s when max_counter was first accepted
    last_battery_at: float | None = None
    last_flags: int = 0


@dataclass
class Batch:
    samples: list[tuple] = field(default_factory=list)       # rssi_samples rows
    last_seen: dict[str, datetime] = field(default_factory=dict)
    counters: dict[str, tuple[int, datetime]] = field(default_factory=dict)
    battery: list[tuple] = field(default_factory=list)       # (time, tag, mv, flags)
    unknown: dict[str, dict] = field(default_factory=dict)
    security: list[tuple[str, str, dict]] = field(default_factory=list)   # (type, tag, detail)


def _to_dt(ms: float) -> datetime:
    return datetime.fromtimestamp(ms / 1000.0, tz=timezone.utc)


def process_tags_message(msg: dict, gw_id: str, now: datetime, tags: dict[str, TagInfo],
                         s: Settings) -> Batch:
    b = Batch()
    now_ms = now.timestamp() * 1000.0
    now_s = now.timestamp()

    # Gateway clock correction: trust gateway timestamps only when NTP-synced and close to ours
    ts = msg.get("ts")
    offset_ms = 0.0
    if isinstance(ts, (int, float)) and ts > 0:
        if not msg.get("ts_ok", False) or abs(now_ms - ts) > s.time_skew_tolerance_ms:
            offset_ms = now_ms - ts
    else:
        offset_ms = None  # type: ignore[assignment]

    for e in msg.get("tags", []):
        try:
            tid = str(e["id"]).lower()
            ctr = int(e["ctr"])
            ver = int(e.get("ver", 1))
            bat = int(e.get("bat", 0))
            fl = int(e.get("fl", 0))
            mac = str(e["mac"])
            n = int(e["n"])
            rmax = int(e["rmax"])
            rmed = int(e["rmed"])
            t1 = float(e.get("t1", 0))
            tag_int = int(tid, 16)
        except (KeyError, TypeError, ValueError):
            continue
        if len(tid) != 8 or n <= 0:
            continue

        t = now if offset_ms is None or t1 <= 0 else _to_dt(t1 + offset_ms)
        if t > now:
            t = now

        info = tags.get(tid)
        if info is None or not info.active or info.key is None or (fl & payload.FLAG_UNPROVISIONED):
            reason = "UNPROVISIONED" if (fl & payload.FLAG_UNPROVISIONED) else "UNREGISTERED"
            u = b.unknown.get(tid)
            if u is None or rmed > u["rssi"]:
                b.unknown[tid] = {"time": t, "gateway": gw_id, "rssi": rmed, "flags": fl,
                                  "reason": reason, "count": n}
            continue

        if not payload.verify_mac(info.key, s.tag_company_id, ver, tag_int, ctr, bat, fl, mac):
            b.security.append(("TAMPER", tid, {"gateway": gw_id, "counter": ctr, "rssi": rmed}))
            continue

        new_counter = False
        if info.max_counter is None or ctr > info.max_counter:
            info.max_counter = ctr
            info.max_counter_seen = now_s
            new_counter = True
            b.counters[tid] = (ctr, t)
        elif ctr == info.max_counter:
            if now_s - info.max_counter_seen > s.replay_grace_s:
                b.security.append(("REPLAY", tid, {"gateway": gw_id, "counter": ctr,
                                                   "max_counter": info.max_counter,
                                                   "age_s": round(now_s - info.max_counter_seen)}))
                continue
        else:
            if info.max_counter - ctr > 1:
                b.security.append(("REPLAY", tid, {"gateway": gw_id, "counter": ctr,
                                                   "max_counter": info.max_counter}))
            continue   # one-behind packets (late batch) are dropped silently

        b.samples.append((t, tid, gw_id, min(n, 32767), rmax, rmed, ctr))
        if tid not in b.last_seen or t > b.last_seen[tid]:
            b.last_seen[tid] = t

        mv = payload.batt_decode(bat)
        if new_counter and mv is not None:
            batt_flags = fl & (payload.FLAG_LOW_BATT | payload.FLAG_CRIT_BATT)
            due = (info.last_battery_at is None
                   or now_s - info.last_battery_at >= s.battery_sample_period_s
                   or batt_flags != (info.last_flags & (payload.FLAG_LOW_BATT | payload.FLAG_CRIT_BATT))
                   or fl & payload.FLAG_COLD_BOOT)
            if due:
                b.battery.append((t, tid, mv, fl))
                info.last_battery_at = now_s
            info.last_flags = fl
    return b


# ----------------------------------------------------------------------------- worker

class Ingestor:
    def __init__(self, pool, s: Settings = settings):
        self.pool = pool
        self.s = s
        self.tags: dict[str, TagInfo] = {}
        self.known_gateways: set[str] = set()
        self._sec_last: dict[tuple[str, str], float] = {}
        self.stats = {"msgs": 0, "samples": 0, "rejected": 0}

    async def refresh_tags(self) -> None:
        async with self.pool.acquire() as c:
            rows = await c.fetch(
                "SELECT id, key, active, max_counter, extract(epoch FROM max_counter_at) AS mca, "
                "extract(epoch FROM last_battery_at) AS lba, coalesce(last_flags,0) AS lf FROM tags")
            gws = await c.fetch("SELECT id FROM gateways")
        fresh: dict[str, TagInfo] = {}
        for r in rows:
            key = bytes(r["key"]) if r["key"] is not None else None
            old = self.tags.get(r["id"])
            if old is not None and old.key == key:
                old.active = r["active"]
                if r["max_counter"] is not None and (old.max_counter is None or r["max_counter"] > old.max_counter):
                    old.max_counter = r["max_counter"]
                fresh[r["id"]] = old
            else:   # new tag or re-provisioned (new key): adopt DB state
                fresh[r["id"]] = TagInfo(key=key, active=r["active"], max_counter=r["max_counter"],
                                         max_counter_seen=float(r["mca"] or 0.0),
                                         last_battery_at=float(r["lba"]) if r["lba"] else None,
                                         last_flags=r["lf"])
        self.tags = fresh
        self.known_gateways = {g["id"] for g in gws}

    async def ensure_gateway(self, c, gw_id: str) -> None:
        if gw_id not in self.known_gateways:
            await c.execute("INSERT INTO gateways (id, name) VALUES ($1, $1) ON CONFLICT DO NOTHING", gw_id)
            self.known_gateways.add(gw_id)
            log.info("new gateway registered (unplaced): %s", gw_id)

    async def handle_tags(self, gw_id: str, msg: dict) -> None:
        now = datetime.now(timezone.utc)
        b = process_tags_message(msg, gw_id, now, self.tags, self.s)
        self.stats["msgs"] += 1
        self.stats["samples"] += len(b.samples)
        async with self.pool.acquire() as c:
            async with c.transaction():
                await self.ensure_gateway(c, gw_id)
                await c.execute("UPDATE gateways SET last_data = $2 WHERE id = $1", gw_id, now)
                if b.samples:
                    await c.copy_records_to_table(
                        "rssi_samples", records=b.samples,
                        columns=["time", "tag_id", "gateway_id", "n", "rssi_max", "rssi_med", "counter"])
                if b.last_seen:
                    await c.executemany(
                        "UPDATE tags SET last_seen = GREATEST(coalesce(last_seen, $2), $2) WHERE id = $1",
                        list(b.last_seen.items()))
                if b.counters:
                    await c.executemany(
                        "UPDATE tags SET max_counter = $2, max_counter_at = $3 "
                        "WHERE id = $1 AND (max_counter IS NULL OR max_counter < $2)",
                        [(k, v[0], v[1]) for k, v in b.counters.items()])
                if b.battery:
                    await c.copy_records_to_table("battery_readings", records=b.battery,
                                                  columns=["time", "tag_id", "mv", "flags"])
                    await c.executemany(
                        "UPDATE tags SET last_battery_mv = $3, last_battery_at = $1, last_flags = $4 "
                        "WHERE id = $2", b.battery)
                if b.unknown:
                    await c.executemany(
                        """INSERT INTO unknown_tags (tag_id, first_seen, last_seen, last_gateway, last_rssi,
                                                     flags, reason, seen_count)
                           VALUES ($1, $2, $2, $3, $4, $5, $6, $7)
                           ON CONFLICT (tag_id) DO UPDATE SET last_seen = EXCLUDED.last_seen,
                             last_gateway = EXCLUDED.last_gateway, last_rssi = EXCLUDED.last_rssi,
                             flags = EXCLUDED.flags, reason = EXCLUDED.reason,
                             seen_count = unknown_tags.seen_count + EXCLUDED.seen_count""",
                        [(k, v["time"], v["gateway"], v["rssi"], v["flags"], v["reason"], v["count"])
                         for k, v in b.unknown.items()])
            for typ, tid, detail in b.security:
                self.stats["rejected"] += 1
                key = (typ, tid)
                if time.time() - self._sec_last.get(key, 0) < 600:
                    continue
                self._sec_last[key] = time.time()
                log.warning("%s tag=%s %s", typ, tid, detail)
                msg_txt = ("Invalid MAC – possible spoofed beacon or wrong key" if typ == "TAMPER"
                           else "Old/repeated counter – possible replayed beacon")
                machine = await c.fetchval(
                    "SELECT machine_id FROM tag_machine_map WHERE tag_id = $1 AND valid_to IS NULL", tid)
                await raise_alert(c, typ, "critical", "tag", tid, msg_txt, detail, machine)

    async def handle_status(self, gw_id: str, msg: dict) -> None:
        now = datetime.now(timezone.utc)
        online = bool(msg.get("online", False))
        async with self.pool.acquire() as c:
            await self.ensure_gateway(c, gw_id)
            if not online:
                await c.execute("UPDATE gateways SET status = 'OFFLINE' WHERE id = $1", gw_id)
                await c.execute("INSERT INTO gateway_heartbeats (time, gateway_id, online) VALUES ($1,$2,false)",
                                now, gw_id)
                return
            if "event" in msg:     # ota_start / ota_ok / reboot ...
                log.info("gateway %s event %s %s", gw_id, msg.get("event"), msg.get("detail"))
                await c.execute("UPDATE gateways SET last_heartbeat = $2, status = 'ONLINE' WHERE id = $1",
                                gw_id, now)
                return
            await c.execute(
                """UPDATE gateways SET status = 'ONLINE', last_heartbeat = $2, ip = $3, fw = $4,
                          uptime_s = $5, info = $6 WHERE id = $1""",
                gw_id, now, msg.get("ip"), msg.get("fw"), msg.get("uptime_s"), msg)
            await c.execute(
                """INSERT INTO gateway_heartbeats (time, gateway_id, online, uptime_s, adv_reports, tag_reports,
                       tags_last_win, dropped, heap, min_heap, temp_c, mqtt_reconnects)
                   VALUES ($1,$2,true,$3,$4,$5,$6,$7,$8,$9,$10,$11)""",
                now, gw_id, msg.get("uptime_s"), msg.get("adv_reports"), msg.get("tag_reports"),
                msg.get("tags_last_win"), msg.get("dropped"), msg.get("heap"), msg.get("min_heap"),
                msg.get("temp_c"), msg.get("mqtt_reconnects"))

    async def dispatch(self, topic: str, raw: bytes) -> None:
        parts = topic.split("/")
        if len(parts) != 5 or parts[0] != "rtls" or parts[2] != "gw":
            return
        gw_id, kind = parts[3], parts[4]
        try:
            msg = json.loads(raw)
        except ValueError:
            log.warning("bad JSON from %s", gw_id)
            return
        if not isinstance(msg, dict):
            return
        if kind == "tags":
            await self.handle_tags(gw_id, msg)
        elif kind == "status":
            await self.handle_status(gw_id, msg)


def mqtt_tls_context(s: Settings) -> ssl.SSLContext | None:
    if not s.mqtt_tls:
        return None
    ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH, cafile=s.mqtt_ca)
    ctx.load_cert_chain(s.mqtt_cert, s.mqtt_key)
    return ctx


async def _tag_refresher(ing: Ingestor) -> None:
    while True:
        await asyncio.sleep(60)
        try:
            await ing.refresh_tags()
            log.info("stats %s", ing.stats)
        except Exception:   # noqa: BLE001
            log.exception("tag refresh failed")


async def main() -> None:
    import aiomqtt

    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(name)s: %(message)s")
    pool = await create_pool(max_size=5)
    ing = Ingestor(pool)
    await ing.refresh_tags()
    asyncio.create_task(_tag_refresher(ing))
    while True:
        try:
            async with aiomqtt.Client(hostname=settings.mqtt_host, port=settings.mqtt_port,
                                      identifier="rtls-ingest", tls_context=mqtt_tls_context(settings),
                                      keepalive=30) as client:
                await client.subscribe(f"rtls/{settings.site}/gw/+/tags", qos=0)
                await client.subscribe(f"rtls/{settings.site}/gw/+/status", qos=1)
                log.info("connected to MQTT %s:%s", settings.mqtt_host, settings.mqtt_port)
                async for m in client.messages:
                    try:
                        await ing.dispatch(m.topic.value, m.payload)
                    except Exception:   # noqa: BLE001
                        log.exception("failed to process message on %s", m.topic.value)
        except aiomqtt.MqttError as e:
            log.warning("MQTT error: %s – reconnecting in 5 s", e)
            await asyncio.sleep(5)


if __name__ == "__main__":
    asyncio.run(main())
