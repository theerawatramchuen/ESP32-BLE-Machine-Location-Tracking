"""REST API + static dashboard.  Run:  uvicorn app.api:app --host 0.0.0.0 --port 8000"""
from __future__ import annotations

import json
import os
import re
from contextlib import asynccontextmanager
from datetime import date, datetime, timedelta, timezone
from pathlib import Path
from typing import Literal

from fastapi import Depends, FastAPI, File, HTTPException, Query, Response, UploadFile
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel, Field, field_validator

from .auth import COOKIE, User, current_user, issue_session, ldap_login, require
from .config import settings
from .db import create_pool

STATIC_DIR = Path(__file__).resolve().parent.parent / "static"
ID_RE = re.compile(r"^[A-Za-z0-9_.:-]{1,64}$")


@asynccontextmanager
async def lifespan(app: FastAPI):
    app.state.pool = await create_pool(max_size=10)
    os.makedirs(settings.plans_dir, exist_ok=True)
    yield
    await app.state.pool.close()


app = FastAPI(title="BLE Machine Location API", version="1.0.0", lifespan=lifespan)


def pool():
    return app.state.pool


def rows(rs) -> list[dict]:
    return [dict(r) for r in rs]


# ============================================================================ auth
class LoginIn(BaseModel):
    username: str
    password: str


@app.post("/api/auth/login")
async def login(body: LoginIn, response: Response):
    if settings.auth_mode != "ldap":
        raise HTTPException(400, "login only used with AUTH_MODE=ldap")
    user = ldap_login(body.username, body.password)
    response.set_cookie(COOKIE, issue_session(user), httponly=True, secure=True, samesite="strict",
                        max_age=settings.session_hours * 3600)
    return {"user": user.name, "role": user.role}


@app.post("/api/auth/logout")
async def logout(response: Response):
    response.delete_cookie(COOKIE)
    return {"ok": True}


@app.get("/api/me")
async def me(user: User = Depends(current_user)):
    return {"user": user.name, "role": user.role, "auth_mode": settings.auth_mode,
            "refresh_s": settings.ui_refresh_s}


@app.get("/api/health")
async def health():
    async with pool().acquire() as c:
        await c.fetchval("SELECT 1")
    return {"ok": True}


# ============================================================================ read API (viewer)
@app.get("/api/summary")
async def summary(_: User = Depends(require("viewer"))):
    async with pool().acquire() as c:
        states = await c.fetch("SELECT state, count(*) AS n FROM location_state ls JOIN tags t ON t.id=ls.tag_id "
                               "WHERE t.active GROUP BY state")
        alerts = await c.fetch("SELECT type, severity, count(*) AS n FROM alerts WHERE resolved_at IS NULL "
                               "GROUP BY type, severity")
        gw = await c.fetchrow("SELECT count(*) FILTER (WHERE status='ONLINE') AS online, count(*) AS total "
                              "FROM gateways WHERE enabled AND last_heartbeat IS NOT NULL")
        machines = await c.fetchval("SELECT count(*) FROM machines WHERE active")
    return {"states": {r["state"]: r["n"] for r in states}, "alerts": rows(alerts),
            "gateways": dict(gw), "machines": machines,
            "server_time": datetime.now(timezone.utc)}


@app.get("/api/floors")
async def floors(_: User = Depends(require("viewer"))):
    async with pool().acquire() as c:
        return rows(await c.fetch(
            """SELECT f.*, (SELECT count(*) FROM zones z WHERE z.floor_id=f.id) AS zones,
                      (SELECT count(*) FROM gateways g WHERE g.floor_id=f.id) AS gateways,
                      (SELECT count(*) FROM location_state ls WHERE ls.floor_id=f.id) AS tags
               FROM floors f ORDER BY sort_order, building, id"""))


MACHINE_SELECT = """
SELECT m.id, m.name, m.area, m.home_floor, tm.tag_id,
       ls.zone_id, z.name AS zone_name, z.area AS zone_area, ls.floor_id, f.name AS floor_name,
       f.building, ls.state, ls.confidence, ls.last_seen, ls.since, ls.candidate_zone, ls.n_gateways,
       ls.margin_db, t.battery_pct, t.battery_days_left, t.last_battery_mv, t.last_battery_at
FROM machines m
LEFT JOIN tag_machine_map tm ON tm.machine_id = m.id AND tm.valid_to IS NULL
LEFT JOIN tags t ON t.id = tm.tag_id
LEFT JOIN location_state ls ON ls.tag_id = tm.tag_id
LEFT JOIN zones z ON z.id = ls.zone_id
LEFT JOIN floors f ON f.id = ls.floor_id
"""


@app.get("/api/floors/{floor_id}/map")
async def floor_map(floor_id: str, _: User = Depends(require("viewer"))):
    async with pool().acquire() as c:
        f = await c.fetchrow("SELECT * FROM floors WHERE id=$1", floor_id)
        if not f:
            raise HTTPException(404, "floor not found")
        zones = await c.fetch("SELECT id, name, area, polygon, cx, cy FROM zones WHERE floor_id=$1 ORDER BY id",
                              floor_id)
        gws = await c.fetch("SELECT id, name, zone_id, x_m, y_m, status, last_heartbeat FROM gateways "
                            "WHERE floor_id=$1 ORDER BY id", floor_id)
        machines = await c.fetch(MACHINE_SELECT + " WHERE m.active AND ls.floor_id=$1 ORDER BY m.id", floor_id)
    return {"floor": dict(f), "zones": rows(zones), "gateways": rows(gws), "machines": rows(machines)}


@app.get("/api/machines")
async def machines(q: str | None = None, floor: str | None = None, state: str | None = None,
                   limit: int = Query(200, le=2000), _: User = Depends(require("viewer"))):
    like = f"%{q.strip()}%" if q and q.strip() else None
    async with pool().acquire() as c:
        return rows(await c.fetch(
            MACHINE_SELECT + """ WHERE m.active
              AND ($1::text IS NULL OR m.id ILIKE $1 OR m.name ILIKE $1 OR m.area ILIKE $1 OR tm.tag_id ILIKE $1
                   OR z.name ILIKE $1)
              AND ($2::text IS NULL OR ls.floor_id = $2)
              AND ($3::text IS NULL OR ls.state = $3)
              ORDER BY m.id LIMIT $4""", like, floor, state, limit))


@app.get("/api/machines/{machine_id}")
async def machine_detail(machine_id: str, days: int = Query(90, le=730), _: User = Depends(require("viewer"))):
    since = datetime.now(timezone.utc) - timedelta(days=days)
    async with pool().acquire() as c:
        m = await c.fetchrow(MACHINE_SELECT + " WHERE m.id=$1", machine_id)
        if not m:
            raise HTTPException(404, "machine not found")
        events = await c.fetch(
            """SELECT e.time, e.tag_id, e.event_type, e.from_zone, fz.name AS from_name, e.to_zone,
                      tz.name AS to_name, e.confidence, e.detail
               FROM location_events e LEFT JOIN zones fz ON fz.id=e.from_zone LEFT JOIN zones tz ON tz.id=e.to_zone
               WHERE e.machine_id=$1 ORDER BY e.time DESC LIMIT 200""", machine_id)
        tag_hist = await c.fetch("SELECT tag_id, valid_from, valid_to, note FROM tag_machine_map "
                                 "WHERE machine_id=$1 ORDER BY valid_from DESC", machine_id)
        batt = []
        if m["tag_id"]:
            batt = await c.fetch(
                """SELECT to_timestamp(floor(extract(epoch FROM time)/3600)*3600) AS time, round(avg(mv)) AS mv
                   FROM battery_readings WHERE tag_id=$1 AND time > $2 GROUP BY 1 ORDER BY 1""",
                m["tag_id"], since)
        maint = await c.fetch("SELECT time, tag_id, action, user_name, note FROM maintenance_log "
                              "WHERE machine_id=$1 OR tag_id=$2 ORDER BY time DESC LIMIT 100",
                              machine_id, m["tag_id"])
        top = await c.fetchrow("SELECT top, usual_gateways FROM location_state WHERE tag_id=$1", m["tag_id"])
    return {"machine": dict(m), "events": rows(events), "tag_history": rows(tag_hist),
            "battery": [{"time": r["time"], "mv": float(r["mv"])} for r in batt],
            "maintenance": rows(maint), "location_detail": dict(top) if top else None}


@app.get("/api/alerts")
async def alerts(status: Literal["open", "all"] = "open", type: str | None = None,
                 limit: int = Query(500, le=5000), _: User = Depends(require("viewer"))):
    async with pool().acquire() as c:
        return rows(await c.fetch(
            """SELECT a.*, m.name AS machine_name FROM alerts a LEFT JOIN machines m ON m.id=a.machine_id
               WHERE ($1 = 'all' OR a.resolved_at IS NULL) AND ($2::text IS NULL OR a.type=$2)
               ORDER BY (a.severity='critical') DESC, a.updated_at DESC LIMIT $3""", status, type, limit))


@app.get("/api/battery/worklist")
async def battery_worklist(_: User = Depends(require("viewer"))):
    async with pool().acquire() as c:
        return rows(await c.fetch(
            """SELECT t.id AS tag_id, tm.machine_id, m.name AS machine_name, m.area, ls.zone_id,
                      z.name AS zone_name, f.name AS floor_name, t.last_battery_mv, t.last_battery_at,
                      t.battery_pct, t.battery_days_left, t.battery_method, t.capacity_mah, t.interval_s,
                      (SELECT max(time) FROM maintenance_log ml WHERE ml.tag_id=t.id
                         AND ml.action IN ('BATTERY_SWAP','CHARGE')) AS last_service
               FROM tags t
               LEFT JOIN tag_machine_map tm ON tm.tag_id=t.id AND tm.valid_to IS NULL
               LEFT JOIN machines m ON m.id=tm.machine_id
               LEFT JOIN location_state ls ON ls.tag_id=t.id
               LEFT JOIN zones z ON z.id=ls.zone_id
               LEFT JOIN floors f ON f.id=ls.floor_id
               WHERE t.active
               ORDER BY t.battery_days_left ASC NULLS LAST, t.last_battery_mv ASC NULLS LAST"""))


@app.get("/api/gateways")
async def gateways(_: User = Depends(require("viewer"))):
    async with pool().acquire() as c:
        return rows(await c.fetch(
            """SELECT g.id, g.name, g.floor_id, g.zone_id, g.x_m, g.y_m, g.status, g.last_heartbeat,
                      g.last_data, g.ip, g.fw, g.uptime_s, g.enabled,
                      (g.info->>'tags_last_win')::int AS tags_last_win,
                      (g.info->>'adv_reports')::bigint AS adv_reports,
                      (g.info->>'min_heap')::bigint AS min_heap
               FROM gateways g ORDER BY g.floor_id NULLS LAST, g.id"""))


@app.get("/api/tags")
async def tags(_: User = Depends(require("viewer"))):
    async with pool().acquire() as c:
        return rows(await c.fetch(
            """SELECT t.id, t.hw_rev, t.battery_type, t.capacity_mah, t.interval_s, t.install_date, t.active,
                      t.last_seen, t.max_counter, t.last_battery_mv, t.battery_pct, t.battery_days_left,
                      (t.key IS NOT NULL) AS has_key, tm.machine_id
               FROM tags t LEFT JOIN tag_machine_map tm ON tm.tag_id=t.id AND tm.valid_to IS NULL
               ORDER BY t.id"""))


@app.get("/api/unknown-tags")
async def unknown_tags(_: User = Depends(require("viewer"))):
    async with pool().acquire() as c:
        return rows(await c.fetch("SELECT * FROM unknown_tags WHERE last_seen > now() - interval '7 days' "
                                  "ORDER BY last_seen DESC LIMIT 500"))


# ============================================================================ maintenance role
@app.post("/api/alerts/{alert_id}/ack")
async def ack_alert(alert_id: int, user: User = Depends(require("maintenance"))):
    async with pool().acquire() as c:
        r = await c.execute("UPDATE alerts SET acked_at=now(), acked_by=$2 WHERE id=$1 AND acked_at IS NULL",
                            alert_id, user.name)
    return {"ok": r.endswith("1")}


class MaintenanceIn(BaseModel):
    tag_id: str | None = None
    machine_id: str | None = None
    action: Literal["BATTERY_SWAP", "CHARGE", "INSTALL", "REMOVE", "REPAIR", "NOTE"]
    note: str | None = Field(None, max_length=1000)


@app.post("/api/maintenance")
async def add_maintenance(body: MaintenanceIn, user: User = Depends(require("maintenance"))):
    if not body.tag_id and not body.machine_id:
        raise HTTPException(400, "tag_id or machine_id required")
    async with pool().acquire() as c:
        tag_id = body.tag_id.lower() if body.tag_id else None
        machine_id = body.machine_id
        if tag_id and not machine_id:
            machine_id = await c.fetchval("SELECT machine_id FROM tag_machine_map WHERE tag_id=$1 AND valid_to IS NULL",
                                          tag_id)
        await c.execute("INSERT INTO maintenance_log (tag_id, machine_id, action, user_name, note) "
                        "VALUES ($1,$2,$3,$4,$5)", tag_id, machine_id, body.action, user.name, body.note)
    return {"ok": True}


# ============================================================================ admin role
def _check_id(v: str) -> str:
    if not ID_RE.match(v):
        raise ValueError("invalid id (allowed: A-Z a-z 0-9 _ . : -, max 64)")
    return v


class FloorIn(BaseModel):
    id: str
    building: str
    name: str
    width_m: float = Field(gt=0, le=2000)
    height_m: float = Field(gt=0, le=2000)
    sort_order: int = 0
    v_id = field_validator("id")(_check_id)


class ZoneIn(BaseModel):
    id: str
    floor_id: str
    name: str
    area: str | None = None
    polygon: list[tuple[float, float]] = Field(min_length=3)
    v_id = field_validator("id")(_check_id)


class GatewayIn(BaseModel):
    name: str | None = None
    floor_id: str | None = None
    zone_id: str | None = None
    x_m: float | None = None
    y_m: float | None = None
    z_m: float | None = None
    enabled: bool = True


class MachineIn(BaseModel):
    id: str
    name: str
    area: str | None = None
    home_floor: str | None = None
    notes: str | None = None
    active: bool = True
    v_id = field_validator("id")(_check_id)


class TagIn(BaseModel):
    id: str = Field(pattern=r"^[0-9a-fA-F]{8}$")
    key_hex: str | None = Field(None, pattern=r"^[0-9a-fA-F]{32}$")
    hw_rev: str | None = None
    battery_type: str = "LiPo 1S"
    capacity_mah: int = Field(2000, gt=0, le=20000)
    interval_s: int = Field(120, ge=10, le=3600)
    install_date: date | None = None
    active: bool = True
    machine_id: str | None = None


class AssignIn(BaseModel):
    machine_id: str | None = None      # None = unassign
    note: str | None = None


class GatewayCmdIn(BaseModel):
    cmd: Literal["ota", "reboot", "heartbeat"]
    url: str | None = Field(None, pattern=r"^https://")


class FingerprintTrainIn(BaseModel):
    tag_id: str
    zone_id: str
    start: datetime
    end: datetime


def centroid(poly: list[tuple[float, float]]) -> tuple[float, float]:
    a = cx = cy = 0.0
    n = len(poly)
    for i in range(n):
        x0, y0 = poly[i]
        x1, y1 = poly[(i + 1) % n]
        cr = x0 * y1 - x1 * y0
        a += cr
        cx += (x0 + x1) * cr
        cy += (y0 + y1) * cr
    if abs(a) < 1e-9:
        return sum(p[0] for p in poly) / n, sum(p[1] for p in poly) / n
    return cx / (3 * a), cy / (3 * a)


@app.post("/api/floors")
async def upsert_floors(body: list[FloorIn], _: User = Depends(require("admin"))):
    async with pool().acquire() as c:
        await c.executemany(
            """INSERT INTO floors (id, building, name, width_m, height_m, sort_order) VALUES ($1,$2,$3,$4,$5,$6)
               ON CONFLICT (id) DO UPDATE SET building=EXCLUDED.building, name=EXCLUDED.name,
                 width_m=EXCLUDED.width_m, height_m=EXCLUDED.height_m, sort_order=EXCLUDED.sort_order""",
            [(f.id, f.building, f.name, f.width_m, f.height_m, f.sort_order) for f in body])
    return {"ok": True, "count": len(body)}


@app.post("/api/floors/{floor_id}/plan")
async def upload_plan(floor_id: str, file: UploadFile = File(...), _: User = Depends(require("admin"))):
    ext = (Path(file.filename or "").suffix or ".png").lower()
    if ext not in (".png", ".jpg", ".jpeg", ".svg", ".webp"):
        raise HTTPException(400, "plan must be png/jpg/svg/webp")
    if not ID_RE.match(floor_id):
        raise HTTPException(400, "bad floor id")
    data = await file.read()
    if len(data) > 20 * 1024 * 1024:
        raise HTTPException(413, "max 20 MB")
    name = f"{floor_id}{ext}"
    Path(settings.plans_dir, name).write_bytes(data)
    async with pool().acquire() as c:
        r = await c.execute("UPDATE floors SET plan_url=$2 WHERE id=$1", floor_id,
                            f"/plans/{name}?v={int(datetime.now().timestamp())}")
    if not r.endswith("1"):
        raise HTTPException(404, "floor not found")
    return {"ok": True}


@app.post("/api/zones")
async def upsert_zones(body: list[ZoneIn], _: User = Depends(require("admin"))):
    recs = []
    for z in body:
        cx, cy = centroid(z.polygon)
        recs.append((z.id, z.floor_id, z.name, z.area, [list(p) for p in z.polygon], cx, cy))
    async with pool().acquire() as c:
        await c.executemany(
            """INSERT INTO zones (id, floor_id, name, area, polygon, cx, cy) VALUES ($1,$2,$3,$4,$5,$6,$7)
               ON CONFLICT (id) DO UPDATE SET floor_id=EXCLUDED.floor_id, name=EXCLUDED.name, area=EXCLUDED.area,
                 polygon=EXCLUDED.polygon, cx=EXCLUDED.cx, cy=EXCLUDED.cy""", recs)
    return {"ok": True, "count": len(recs)}


@app.put("/api/gateways/{gw_id}")
async def upsert_gateway(gw_id: str, body: GatewayIn, _: User = Depends(require("admin"))):
    if not ID_RE.match(gw_id):
        raise HTTPException(400, "bad gateway id")
    async with pool().acquire() as c:
        await c.execute(
            """INSERT INTO gateways (id, name, floor_id, zone_id, x_m, y_m, z_m, enabled)
               VALUES ($1, coalesce($2,$1), $3, $4, $5, $6, $7, $8)
               ON CONFLICT (id) DO UPDATE SET name=coalesce(EXCLUDED.name, gateways.name), floor_id=EXCLUDED.floor_id,
                 zone_id=EXCLUDED.zone_id, x_m=EXCLUDED.x_m, y_m=EXCLUDED.y_m, z_m=EXCLUDED.z_m,
                 enabled=EXCLUDED.enabled""",
            gw_id, body.name, body.floor_id, body.zone_id, body.x_m, body.y_m, body.z_m, body.enabled)
    return {"ok": True}


@app.post("/api/gateways/{gw_id}/cmd")
async def gateway_cmd(gw_id: str, body: GatewayCmdIn, _: User = Depends(require("admin"))):
    import aiomqtt
    from .ingest import mqtt_tls_context

    if gw_id != "all" and not ID_RE.match(gw_id):
        raise HTTPException(400, "bad gateway id")
    if body.cmd == "ota" and not body.url:
        raise HTTPException(400, "url required for ota")
    payload = {"cmd": body.cmd}
    if body.url:
        payload["url"] = body.url
    async with aiomqtt.Client(hostname=settings.mqtt_host, port=settings.mqtt_port, identifier="rtls-api-cmd",
                              tls_context=mqtt_tls_context(settings)) as client:
        await client.publish(f"rtls/{settings.site}/gw/{gw_id}/cmd", json.dumps(payload), qos=1)
    return {"ok": True}


@app.post("/api/machines")
async def upsert_machines(body: list[MachineIn], _: User = Depends(require("admin"))):
    async with pool().acquire() as c:
        await c.executemany(
            """INSERT INTO machines (id, name, area, home_floor, notes, active) VALUES ($1,$2,$3,$4,$5,$6)
               ON CONFLICT (id) DO UPDATE SET name=EXCLUDED.name, area=EXCLUDED.area,
                 home_floor=EXCLUDED.home_floor, notes=EXCLUDED.notes, active=EXCLUDED.active""",
            [(m.id, m.name, m.area, m.home_floor, m.notes, m.active) for m in body])
    return {"ok": True, "count": len(body)}


async def _assign(c, tag_id: str, machine_id: str | None, user: str, note: str | None) -> None:
    await c.execute("UPDATE tag_machine_map SET valid_to=now() WHERE tag_id=$1 AND valid_to IS NULL", tag_id)
    if machine_id:
        if not await c.fetchval("SELECT 1 FROM machines WHERE id=$1", machine_id):
            raise HTTPException(404, f"machine {machine_id} not found")
        await c.execute("UPDATE tag_machine_map SET valid_to=now() WHERE machine_id=$1 AND valid_to IS NULL",
                        machine_id)
        await c.execute("INSERT INTO tag_machine_map (tag_id, machine_id, note) VALUES ($1,$2,$3)",
                        tag_id, machine_id, note)
    await c.execute("INSERT INTO maintenance_log (tag_id, machine_id, action, user_name, note) VALUES ($1,$2,$3,$4,$5)",
                    tag_id, machine_id, "INSTALL" if machine_id else "REMOVE", user, note)


@app.post("/api/tags")
async def register_tag(body: TagIn, user: User = Depends(require("admin"))):
    """Register / re-provision a tag. A new key resets the replay counter state."""
    tid = body.id.lower()
    key = bytes.fromhex(body.key_hex) if body.key_hex else None
    async with pool().acquire() as c:
        async with c.transaction():
            await c.execute(
                """INSERT INTO tags (id, key, hw_rev, battery_type, capacity_mah, interval_s, install_date, active)
                   VALUES ($1,$2,$3,$4,$5,$6,coalesce($7, current_date),$8)
                   ON CONFLICT (id) DO UPDATE SET
                     key = coalesce(EXCLUDED.key, tags.key),
                     max_counter = CASE WHEN EXCLUDED.key IS NOT NULL AND EXCLUDED.key IS DISTINCT FROM tags.key
                                        THEN NULL ELSE tags.max_counter END,
                     max_counter_at = CASE WHEN EXCLUDED.key IS NOT NULL AND EXCLUDED.key IS DISTINCT FROM tags.key
                                        THEN NULL ELSE tags.max_counter_at END,
                     hw_rev=EXCLUDED.hw_rev, battery_type=EXCLUDED.battery_type,
                     capacity_mah=EXCLUDED.capacity_mah, interval_s=EXCLUDED.interval_s,
                     install_date=coalesce($7, tags.install_date), active=EXCLUDED.active""",
                tid, key, body.hw_rev, body.battery_type, body.capacity_mah, body.interval_s,
                body.install_date, body.active)
            await c.execute("DELETE FROM unknown_tags WHERE tag_id=$1", tid)
            if body.machine_id:
                await _assign(c, tid, body.machine_id, user.name, "registered")
    return {"ok": True, "tag_id": tid}


@app.post("/api/tags/{tag_id}/assign")
async def assign_tag(tag_id: str, body: AssignIn, user: User = Depends(require("admin"))):
    tid = tag_id.lower()
    async with pool().acquire() as c:
        async with c.transaction():
            if not await c.fetchval("SELECT 1 FROM tags WHERE id=$1", tid):
                raise HTTPException(404, "tag not found")
            await _assign(c, tid, body.machine_id, user.name, body.note)
    return {"ok": True}


@app.post("/api/tags/{tag_id}/reset-counter")
async def reset_counter(tag_id: str, _: User = Depends(require("admin"))):
    """Use after re-flashing a tag (its counter restarted). The ingest worker picks it up within 60 s
    only if the key also changed; otherwise restart the ingest service."""
    async with pool().acquire() as c:
        await c.execute("UPDATE tags SET max_counter=NULL, max_counter_at=NULL WHERE id=$1", tag_id.lower())
    return {"ok": True}


@app.post("/api/fingerprints/train")
async def train_fingerprint(body: FingerprintTrainIn, _: User = Depends(require("admin"))):
    """Learn a zone fingerprint from a reference tag held in `zone_id` between start and end."""
    if body.end <= body.start:
        raise HTTPException(400, "end must be after start")
    async with pool().acquire() as c:
        stats = await c.fetch(
            """SELECT gateway_id, avg(rssi_med) AS mean, stddev_samp(rssi_med) AS std, count(*) AS n
               FROM rssi_samples WHERE tag_id=$1 AND time BETWEEN $2 AND $3
               GROUP BY gateway_id HAVING count(*) >= 3""", body.tag_id.lower(), body.start, body.end)
        if not stats:
            raise HTTPException(404, "no samples for that tag/time range")
        await c.executemany(
            """INSERT INTO zone_fingerprints (zone_id, gateway_id, mean_rssi, std_rssi, n, updated_at)
               VALUES ($1,$2,$3,$4,$5, now())
               ON CONFLICT (zone_id, gateway_id) DO UPDATE SET mean_rssi=EXCLUDED.mean_rssi,
                 std_rssi=EXCLUDED.std_rssi, n=EXCLUDED.n, updated_at=now()""",
            [(body.zone_id, s["gateway_id"], float(s["mean"]), float(s["std"] or 0), s["n"]) for s in stats])
    return {"ok": True, "gateways": len(stats)}


# ============================================================================ static files
os.makedirs(settings.plans_dir, exist_ok=True)
app.mount("/plans", StaticFiles(directory=settings.plans_dir), name="plans")
app.mount("/", StaticFiles(directory=STATIC_DIR, html=True), name="ui")
