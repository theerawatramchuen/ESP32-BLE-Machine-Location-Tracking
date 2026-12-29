#!/usr/bin/env python3
"""Load floors, zones, gateways and machines from a JSON site file into the API.

  RTLS_API=http://localhost:8000 RTLS_TOKEN=<ADMIN_API_TOKEN> python load_site.py site.json
  python load_site.py site.json --machines-csv machines.csv      (columns: id,name,area,home_floor)

Zones can be listed explicitly ("zones": [{id, floor_id, name, area, polygon}]) or generated with
"zone_grid": {"cell_m": 10} – rows A,B,C… (top to bottom), columns 01,02… (left to right),
IDs "<floor>-<row><col>" e.g. B1-F1-C07.  "gateway_grid" places one gateway at the centre of every
N-th zone (placeholder IDs – replace with the real certificate CNs, or list gateways explicitly).
Only standard library is used.
"""
from __future__ import annotations

import argparse
import csv
import json
import math
import os
import string
import sys
import urllib.request


def call(base: str, token: str, method: str, path: str, body) -> dict:
    req = urllib.request.Request(base.rstrip("/") + path, method=method,
                                 data=json.dumps(body).encode(),
                                 headers={"Content-Type": "application/json", "Authorization": f"Bearer {token}"})
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.loads(r.read() or b"{}")


def row_name(i: int) -> str:
    letters = string.ascii_uppercase
    return letters[i] if i < 26 else letters[i // 26 - 1] + letters[i % 26]


def grid_zones(floor: dict) -> list[dict]:
    g = floor["zone_grid"]
    cell = float(g.get("cell_m", 10))
    cols = math.ceil(floor["width_m"] / cell)
    rows = math.ceil(floor["height_m"] / cell)
    areas = g.get("area_by_row", [])
    zones = []
    for r in range(rows):
        for c in range(cols):
            x0, y0 = c * cell, r * cell
            x1, y1 = min(floor["width_m"], x0 + cell), min(floor["height_m"], y0 + cell)
            zid = f"{floor['id']}-{row_name(r)}{c + 1:02d}"
            zones.append({"id": zid, "floor_id": floor["id"], "name": f"{row_name(r)}{c + 1:02d}",
                          "area": areas[r] if r < len(areas) else None,
                          "polygon": [[x0, y0], [x1, y0], [x1, y1], [x0, y1]]})
    return zones


def centre(poly):
    xs = [p[0] for p in poly]
    ys = [p[1] for p in poly]
    return (min(xs) + max(xs)) / 2, (min(ys) + max(ys)) / 2


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("site_json")
    ap.add_argument("--api", default=os.environ.get("RTLS_API", "http://localhost:8000"))
    ap.add_argument("--token", default=os.environ.get("RTLS_TOKEN", ""))
    ap.add_argument("--machines-csv")
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args()
    site = json.load(open(a.site_json, encoding="utf-8"))

    floors, zones, gateways = [], [], {}
    for f in site.get("floors", []):
        floors.append({k: f[k] for k in ("id", "building", "name", "width_m", "height_m")} |
                      {"sort_order": f.get("sort_order", len(floors))})
        fz = grid_zones(f) if "zone_grid" in f else []
        zones += fz
        gg = f.get("gateway_grid")
        if gg:
            n = max(1, int(gg.get("every_n_zones", 1)))
            for i, z in enumerate(fz):
                if i % n:
                    continue
                x, y = centre(z["polygon"])
                gid = f"{gg.get('id_prefix', 'gw-')}{z['name'].lower()}"
                gateways[z["id"]] = {"id": gid, "floor_id": f["id"], "zone_id": z["id"], "x_m": x, "y_m": y,
                                     "z_m": gg.get("z_m")}
    zones += site.get("zones", [])
    for g in site.get("gateways", []):
        if g.get("zone_id") in gateways:
            del gateways[g["zone_id"]]
        gateways[g["id"]] = g

    machines = list(site.get("machines", []))
    if a.machines_csv:
        with open(a.machines_csv, newline="", encoding="utf-8-sig") as fh:
            for r in csv.DictReader(fh):
                machines.append({k: (r.get(k) or None) for k in ("id", "name", "area", "home_floor")})

    print(f"{len(floors)} floors, {len(zones)} zones, {len(gateways)} gateways, {len(machines)} machines")
    if a.dry_run:
        return 0
    if not a.token:
        print("set RTLS_TOKEN (ADMIN_API_TOKEN)", file=sys.stderr)
        return 1
    call(a.api, a.token, "POST", "/api/floors", floors)
    for i in range(0, len(zones), 500):
        call(a.api, a.token, "POST", "/api/zones", zones[i:i + 500])
    for g in gateways.values():
        body = {k: g.get(k) for k in ("name", "floor_id", "zone_id", "x_m", "y_m", "z_m")}
        call(a.api, a.token, "PUT", f"/api/gateways/{g['id']}", body)
    for i in range(0, len(machines), 500):
        call(a.api, a.token, "POST", "/api/machines", machines[i:i + 500])
    print("done")
    return 0


if __name__ == "__main__":
    sys.exit(main())
