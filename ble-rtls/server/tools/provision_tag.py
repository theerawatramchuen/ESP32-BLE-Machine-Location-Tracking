#!/usr/bin/env python3
"""Provision a tag in registration mode and register it with the backend.

Steps: hold the magnet on the reed switch while inserting the battery (LED blinks)
-> run this tool within 60 s.

  pip install bleak
  RTLS_API=https://rtls.factory.local RTLS_TOKEN=... \
  python provision_tag.py --machine TST-0001 [--tag-id 0a1b2c3d] [--interval 120] [--passkey 246810]

* Scans for "UTAG-xxxxxxxx", connects, pairs (LE Secure Connections + static passkey; your OS
  Bluetooth agent may ask for the passkey), writes tag ID / random 128-bit key / interval / TX power,
  registers the tag + key with the API, then commits (tag restarts in beacon mode).
* The key is generated here and only sent to the tag and the API – it is never printed or stored
  locally unless --save-key is given.
"""
from __future__ import annotations

import argparse
import asyncio
import json
import os
import secrets
import struct
import sys
import urllib.request

UUID = "6a8b000{}-7f2c-4d3e-9a10-5554414754ab"
CHR_TAG_ID, CHR_KEY, CHR_INTERVAL, CHR_TXPWR, CHR_INFO, CHR_COMMIT = (UUID.format(n) for n in range(2, 8))


def api(base: str, token: str, method: str, path: str, body: dict) -> dict:
    req = urllib.request.Request(base.rstrip("/") + path, method=method, data=json.dumps(body).encode(),
                                 headers={"Content-Type": "application/json", "Authorization": f"Bearer {token}"})
    with urllib.request.urlopen(req, timeout=20) as r:
        return json.loads(r.read() or b"{}")


async def find_tag(name_prefix: str, timeout: float):
    from bleak import BleakScanner
    print(f"scanning {timeout:.0f} s for {name_prefix}* ...")
    found = await BleakScanner.discover(timeout=timeout, return_adv=True)
    cands = [(d, adv) for d, adv in found.values() if (adv.local_name or d.name or "").startswith(name_prefix)]
    if not cands:
        return None
    cands.sort(key=lambda x: x[1].rssi, reverse=True)     # nearest first
    d, adv = cands[0]
    print(f"found {adv.local_name or d.name} rssi {adv.rssi} dBm ({len(cands)} candidate(s))")
    return d


async def run(a) -> int:
    from bleak import BleakClient

    prefix = f"UTAG-{a.tag_id.upper()}" if a.tag_id else "UTAG-"
    dev = await find_tag(prefix, a.scan_s)
    if dev is None:
        print("no tag in registration mode found", file=sys.stderr)
        return 1
    key = secrets.token_bytes(16)
    async with BleakClient(dev, timeout=20) as c:
        try:
            await c.pair(protection_level=2)
        except Exception as e:   # noqa: BLE001 – some backends pair implicitly on first encrypted write
            print(f"pair(): {e} – continuing (OS will pair on demand)")
        info = json.loads((await c.read_gatt_char(CHR_INFO)).decode())
        print("tag info:", info)
        tag_id = a.tag_id.lower() if a.tag_id else info["id"]
        tag_int = int(tag_id, 16)
        await c.write_gatt_char(CHR_TAG_ID, struct.pack("<I", tag_int), response=True)
        await c.write_gatt_char(CHR_KEY, key, response=True)
        await c.write_gatt_char(CHR_INTERVAL, struct.pack("<H", a.interval), response=True)
        await c.write_gatt_char(CHR_TXPWR, struct.pack("<b", a.tx_power), response=True)

        # register in backend BEFORE commit so the first beacon already verifies
        body = {"id": tag_id, "key_hex": key.hex(), "interval_s": a.interval, "hw_rev": a.hw_rev,
                "battery_type": a.battery_type, "capacity_mah": a.capacity}
        if a.machine:
            body["machine_id"] = a.machine
        api(a.api, a.token, "POST", "/api/tags", body)
        print(f"registered tag {tag_id} in backend" + (f", assigned to {a.machine}" if a.machine else ""))

        await c.write_gatt_char(CHR_COMMIT, b"\xa5", response=True)
        print("committed – tag restarts in beacon mode")
    if a.save_key:
        with open(a.save_key, "a", encoding="utf-8") as f:
            f.write(f"{tag_id},{key.hex()}\n")
        os.chmod(a.save_key, 0o600)
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--api", default=os.environ.get("RTLS_API", "http://localhost:8000"))
    ap.add_argument("--token", default=os.environ.get("RTLS_TOKEN", ""))
    ap.add_argument("--machine", help="machine ID to assign")
    ap.add_argument("--tag-id", help="8 hex chars; default = the tag's eFuse-derived ID")
    ap.add_argument("--interval", type=int, default=120)
    ap.add_argument("--tx-power", type=int, default=9)
    ap.add_argument("--hw-rev", default="EVT1")
    ap.add_argument("--battery-type", default="LiPo 1S 2000mAh")
    ap.add_argument("--capacity", type=int, default=2000)
    ap.add_argument("--scan-s", type=float, default=8.0)
    ap.add_argument("--save-key", help="append tag_id,key to this file (keep secure)")
    a = ap.parse_args()
    if not a.token:
        print("set RTLS_TOKEN", file=sys.stderr)
        return 1
    if not 60 <= a.interval <= 300:
        print("interval must be 60..300 s (tag firmware limits)", file=sys.stderr)
        return 1
    return asyncio.run(run(a))


if __name__ == "__main__":
    sys.exit(main())
