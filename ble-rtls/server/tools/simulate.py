#!/usr/bin/env python3
"""End-to-end simulator: N virtual tags heard by the floor's gateways, published as gateway
batches over MQTT exactly like the ESP32 gateway firmware does (same JSON, valid HMACs).

  pip install aiomqtt
  RTLS_API=http://localhost:8000 RTLS_TOKEN=... python simulate.py --floor B1-F1 --tags 600 \
      --mqtt-host localhost --ca ../certs/ca.crt --cert ../certs/rtls-backend.crt --key ../certs/rtls-backend.key

Registers tags SIM00001.. (keys random) and machines SIM-0001.. on first run (--register).
Every --move-every-s one random machine is moved to another zone (check the relocation log).
Radio model: RSSI = -45 - 10*n*log10(d) + N(0, sigma), n = 2.7, packet loss 15 %.
"""
from __future__ import annotations

import argparse
import asyncio
import json
import math
import os
import random
import ssl
import sys
import time
import urllib.request

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "backend"))
from app.payload import compute_mac  # noqa: E402


def api(base, token, method, path, body=None):
    req = urllib.request.Request(base.rstrip("/") + path, method=method,
                                 data=json.dumps(body).encode() if body is not None else None,
                                 headers={"Content-Type": "application/json", "Authorization": f"Bearer {token}"})
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.loads(r.read() or b"{}")


class Tag:
    def __init__(self, idx: int, zone: dict, interval: int):
        self.id = f"{0x51000000 + idx:08x}"
        self.machine = f"SIM-{idx:04d}"
        self.key = random.Random(idx).randbytes(16)      # deterministic so re-runs match the DB
        self.counter = random.randint(1000, 5000)
        self.interval = interval
        self.next_tx = time.time() + random.uniform(0, interval)
        self.batt = random.randint(3700, 4150)
        self.place(zone)

    def place(self, zone: dict):
        self.zone = zone["id"]
        xs = [p[0] for p in zone["polygon"]]
        ys = [p[1] for p in zone["polygon"]]
        self.x = random.uniform(min(xs) + 1, max(xs) - 1)
        self.y = random.uniform(min(ys) + 1, max(ys) - 1)


def rssi_at(d: float, sigma: float) -> float:
    return -45 - 27 * math.log10(max(d, 0.5)) + random.gauss(0, sigma)


async def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--api", default=os.environ.get("RTLS_API", "http://localhost:8000"))
    ap.add_argument("--token", default=os.environ.get("RTLS_TOKEN", ""))
    ap.add_argument("--floor", required=True)
    ap.add_argument("--site", default="site1")
    ap.add_argument("--tags", type=int, default=100)
    ap.add_argument("--interval", type=int, default=120)
    ap.add_argument("--company", type=lambda v: int(v, 0), default=0xFFFF)
    ap.add_argument("--sigma", type=float, default=4.0)
    ap.add_argument("--move-every-s", type=int, default=600)
    ap.add_argument("--register", action="store_true")
    ap.add_argument("--mqtt-host", default="localhost")
    ap.add_argument("--mqtt-port", type=int, default=8883)
    ap.add_argument("--ca")
    ap.add_argument("--cert")
    ap.add_argument("--key")
    ap.add_argument("--dry-run", action="store_true", help="print one batch and exit")
    a = ap.parse_args()

    fmap = api(a.api, a.token, "GET", f"/api/floors/{a.floor}/map")
    zones = fmap["zones"]
    gws = [g for g in fmap["gateways"] if g["x_m"] is not None]
    if not zones or not gws:
        print("floor needs zones and placed gateways (run load_site.py)", file=sys.stderr)
        return 1
    rnd = random.Random(42)
    tags = [Tag(i + 1, rnd.choice(zones), a.interval) for i in range(a.tags)]

    if a.register:
        api(a.api, a.token, "POST", "/api/machines",
            [{"id": t.machine, "name": f"Simulated {t.machine}", "area": "SIM", "home_floor": a.floor} for t in tags])
        for t in tags:
            api(a.api, a.token, "POST", "/api/tags", {"id": t.id, "key_hex": t.key.hex(), "interval_s": t.interval,
                                                      "machine_id": t.machine, "hw_rev": "SIM"})
        print(f"registered {len(tags)} tags/machines")

    batches: dict[str, dict] = {g["id"]: {} for g in gws}
    seq = 0

    def transmit(now: float):
        for t in tags:
            if now < t.next_tx:
                continue
            t.next_tx = now + t.interval * random.uniform(0.95, 1.05)
            t.counter += 1
            raw = max(1, min(255, (t.batt - 2000 + 5) // 10))
            mac = compute_mac(t.key, a.company, 1, int(t.id, 16), t.counter, raw, 0).hex()
            for g in gws:
                d = math.dist((t.x, t.y), (g["x_m"], g["y_m"]))
                for _ in range(3):                          # 3 advertising events per wake
                    if random.random() < 0.15:
                        continue
                    r = round(rssi_at(d, a.sigma))
                    if r < -97:
                        continue
                    e = batches[g["id"]].get(t.id)
                    ms = int(now * 1000)
                    if e is None:
                        batches[g["id"]][t.id] = e = {"id": t.id, "n": 0, "rs": [], "t0": ms, "ctr": t.counter,
                                                      "bat": raw, "fl": 0, "ver": 1, "mac": mac}
                    e["n"] += 1
                    e["rs"].append(r)
                    e["t1"] = ms
                    e["ctr"], e["mac"], e["bat"] = t.counter, mac, raw

    def build(gw_id: str) -> str | None:
        b = batches[gw_id]
        if not b:
            return None
        out = []
        for e in b.values():
            rs = sorted(e.pop("rs"))
            e["rmax"] = rs[-1]
            e["rmed"] = rs[len(rs) // 2]
            out.append(e)
        batches[gw_id] = {}
        return json.dumps({"v": 1, "gw": gw_id, "ts": int(time.time() * 1000), "ts_ok": True, "seq": seq,
                           "part": 0, "win": 10, "dropped": 0, "tags": out})

    if a.dry_run:
        for t in tags:
            t.next_tx = 0
        transmit(time.time())
        for g in gws:
            m = build(g["id"])
            if m:
                print(m[:600], "...")
                return 0
        return 1

    import aiomqtt
    ctx = None
    if a.ca:
        ctx = ssl.create_default_context(cafile=a.ca)
        ctx.load_cert_chain(a.cert, a.key)
    last_move = time.time()
    async with aiomqtt.Client(a.mqtt_host, a.mqtt_port, identifier="rtls-simulator", tls_context=ctx) as client:
        for g in gws:
            await client.publish(f"rtls/{a.site}/gw/{g['id']}/status", json.dumps(
                {"v": 1, "gw": g["id"], "online": True, "uptime_s": 1, "fw": "sim", "ip": "0.0.0.0",
                 "tags_last_win": 0}), qos=1)
        print(f"simulating {len(tags)} tags, {len(gws)} gateways on {a.floor}")
        tick = 0
        while True:
            await asyncio.sleep(1)
            now = time.time()
            transmit(now)
            tick += 1
            if tick % 10 == 0:
                seq += 1
                for g in gws:
                    m = build(g["id"])
                    if m:
                        await client.publish(f"rtls/{a.site}/gw/{g['id']}/tags", m, qos=0)
            if tick % 60 == 0:
                for g in gws:
                    await client.publish(f"rtls/{a.site}/gw/{g['id']}/status", json.dumps(
                        {"v": 1, "gw": g["id"], "online": True, "uptime_s": tick, "fw": "sim", "ip": "0.0.0.0",
                         "tags_last_win": len(tags)}), qos=1)
            if now - last_move > a.move_every_s:
                last_move = now
                t = random.choice(tags)
                old = t.zone
                t.place(random.choice([z for z in zones if z["id"] != old]))
                print(f"MOVE {t.machine} ({t.id}) {old} -> {t.zone}")


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
