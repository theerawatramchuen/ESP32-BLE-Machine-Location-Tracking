# BLE Machine Location Tracking – Tag, Gateway & Dashboard (Rev. 2 implementation)

Implements handoff **Rev. 2** (29 Dec 2026): ESP32-C3 LiPo beacon tags → fixed ESP32 Ethernet/PoE gateways →
MQTT/TLS (Mosquitto) → FastAPI ingest + location engine → PostgreSQL/TimescaleDB → web floor-map dashboard + Grafana.

```
tag-firmware/        ESP-IDF + NimBLE, ESP32-C3 beacon (deep sleep, 3-event burst, HMAC, battery, registration mode)
gateway-firmware/    ESP-IDF + NimBLE, ESP32 + LAN8720 (passive scan, 10 s batches, MQTT/TLS, heartbeat, OTA+rollback)
  tools/make_gw_nvs.py   per-gateway identity + certificates -> NVS partition
server/
  docker-compose.yml     db (TimescaleDB), mqtt (Mosquitto mTLS), ingest, engine, api (+ dashboard), grafana
  db/                    schema (handoff §8.2) + Grafana read-only role
  backend/app/           payload.py, ingest.py, location.py, engine.py, battery.py, api.py, auth.py
  backend/static/        dashboard (no external JS libraries – works on an isolated factory network)
  backend/tests/         unit tests (python -m unittest)
  tools/                 gen_certs.sh, load_site.py, provision_tag.py, simulate.py
tests/host/              host tests for the shared C code + C<->Python HMAC vector check
```

## 1. Advertising payload (tag → gateway → server)

Legacy ADV_NONCONN_IND, 24 bytes, readable by BLE 4.2 gateways:

| Bytes | Field | Notes |
|---|---|---|
| 0–2 | `02 01 04` | Flags |
| 3–4 | `14 FF` | Manufacturer-specific AD, length 20 |
| 5–6 | company ID (LE) | `0xFFFF` (test) – **replace with your SIG company ID** in tag, gateway and `.env` |
| 7–8 | `'U' 'T'` | magic |
| 9 | version | `0x01` |
| 10–13 | tag ID | uint32 LE (default: from eFuse MAC; can be set at provisioning) |
| 14–17 | counter | uint32 LE, monotonic, NVS high-water mark every 64 wakes (skips ahead after a reset) |
| 18 | battery | 0 = unknown, else mV = 2000 + 10 × raw (loaded voltage, measured after the previous burst) |
| 19 | flags | 0x01 low, 0x02 critical, 0x04 cold boot, 0x08 unprovisioned, 0x10 unloaded measurement |
| 20–23 | MAC | first 4 bytes of HMAC-SHA256(128-bit tag key, bytes 5–19) |

The gateway does not hold keys. The server checks the MAC (TAMPER alert if wrong) and the counter (REPLAY alert if it is
old, or repeated more than 60 s later). The same counter from several gateways inside 60 s is normal.

## 2. Tag firmware (ESP32-C3-MINI-1(U)-N4X)

Build (ESP-IDF **v5.3.x or v5.4.x**):
```
cd tag-firmware
idf.py set-target esp32c3
idf.py menuconfig          # "Machine BLE Tag": company ID, interval, pins, passkey
idf.py build flash         # via USB-Serial/JTAG pads (GPIO18/19)
```
Each wake: timer wake → NVS init → build payload → NimBLE init → **one burst of exactly 3 advertising events**
(extended-advertising API with legacy PDU, `max_events = 3`, 20–30 ms apart, channels 37/38/39) → measure battery
(loaded) → NimBLE deinit → deep sleep for 120 s ± 5 % jitter (× 3 when the battery is critical). Fast-boot settings are
in `sdkconfig.defaults`: no boot/app logs, no image validation on deep-sleep wake, 80 MHz, no Wi-Fi.

Default pins (Kconfig):

| Function | GPIO | Hardware |
|---|---|---|
| VBAT sense (ADC1) | 3 | 2 × 1 MΩ divider + 100 nF (`TAG_VBAT_EN_GPIO=-1`), or switched divider: set the enable GPIO (e.g. 4) and fit a pull resistor that keeps the switch off |
| Registration input | 5 | reed switch / button to GND (internal pull-up used only at boot). **Do not use GPIO9** (BOOT strap) |
| LED | 10 | blinks only at boot and in registration mode |
| USB-Serial/JTAG | 18/19 | Tag-Connect / pogo pads |

Power path (from the handoff, not changed here): LiPo + PCM → TPS7A0233 → 3V3, ≥ 10 µF + 0.1 µF at VDD3P3 plus ≥ 100 µF
low-leakage bulk. The LiPo must never connect directly to VDD.

**Registration mode:** hold the magnet while inserting the battery → connectable for 60 s as `UTAG-xxxxxxxx`.
GATT service `6a8b0001-7f2c-4d3e-9a10-5554414754ab` with characteristics `…0002` tag ID, `…0003` key (write only),
`…0004` interval (60–300 s), `…0005` TX power, `…0006` info (JSON), `…0007` commit (`0xA5`). Writes need
LE Secure Connections pairing with the static passkey `CONFIG_TAG_PROV_PASSKEY` (default 246810 – **change it**).

## 3. Gateway firmware (Olimex ESP32-POE-ISO or WT32-ETH01)

```
cd gateway-firmware
idf.py set-target esp32
idf.py menuconfig                       # "BLE Gateway": board, company ID, batch / heartbeat periods
idf.py build flash
../server/tools/gen_certs.sh gateway gw-b1f1-a01
python tools/make_gw_nvs.py --gw-id gw-b1f1-a01 --site site1 --uri mqtts://rtls-mqtt.factory.local:8883 \
   --ca ../server/certs/ca.crt --cert ../server/certs/gw-b1f1-a01.crt --key ../server/certs/gw-b1f1-a01.key \
   --out gw.bin
esptool.py --chip esp32 write_flash 0x9000 gw.bin
```
* Scanning: passive, interval = window = 50 ms (100 % duty cycle), duplicate filter off. Only the Ethernet radio
  is used, so BLE keeps all of the 2.4 GHz radio time.
* Every 10 s: per-tag summary (`n`, `rmax`, `rmed` over the last 8 readings, `t0`, `t1`, newest `ctr`/`bat`/`fl`/`mac`),
  max 50 tags per message, QoS 0 → `rtls/<site>/gw/<gw_id>/tags`.
* Every 60 s: heartbeat (uptime, scan counts, tags per window, heap, fw, IP, temperature where the chip has a sensor)
  → `rtls/<site>/gw/<gw_id>/status` (retained). LWT `{"online":false}`.
* Commands on `rtls/<site>/gw/<gw_id|all>/cmd`: `{"cmd":"ota","url":"https://…"}`, `reboot`, `heartbeat`.
  OTA uses the same CA and client certificate. The new image rolls back automatically if it does not reach the
  broker within 10 min.
* NTP is used for timestamps. If the gateway clock is wrong, the server corrects the timestamps.
* Watchdog: scanning restarts after 1 min with no advertising reports. The gateway reboots after 10 min.

## 4. Server

```
cd server
cp .env.example .env                    # set all secrets
./tools/gen_certs.sh init rtls-mqtt.factory.local
docker compose up -d --build
RTLS_TOKEN=<ADMIN_API_TOKEN> python tools/load_site.py tools/site.example.json   # floors, 10 m zone grid, gateways, machines
```
* Dashboard: `http://<server>:8000/`. API docs: `/docs`. Grafana (gateway and system health): `:3000`.
  Put an HTTPS reverse proxy in front of the dashboard in production.
* Floor plan image: `POST /api/floors/{id}/plan` (admin). Zones and gateways use metres, with the origin at the top-left.
* Auth (`AUTH_MODE`): `none` (pilot), `proxy` (SSO reverse proxy headers → roles), or `ldap` (AD bind → signed cookie).
  Roles are viewer, maintenance and admin. Tools use `ADMIN_API_TOKEN`.
* Simulate a floor end to end: `python tools/simulate.py --floor B1-F1 --tags 600 --register --ca ../certs/ca.crt --cert ../certs/rtls-backend.crt --key ../certs/rtls-backend.key`

**Location engine (handoff §6):** it runs every 120 s over a 5-min sliding window and uses the median of the
gateway medians. Methods: `weighted` (default: RSSI power sum of the top-4 gateways, grouped by zone), `strongest`,
or `fingerprint` (train with `POST /api/fingerprints/train` using a reference tag; needed if you use one gateway per
2 zones). Rules:
- A relocation needs 3 consecutive winning evaluations and at least 4 dB over the current zone.
- `UNCERTAIN` means fewer than 2 gateways heard the tag, or the top-2 zones are within 3 dB.
- `MISSING` means no packets for 26 min (the alert is raised within 30 min).
- `GATEWAY_FAULT` means the tag's usual gateways are all offline.
- Confidence (0–100) = 40 % gateway count + 40 % margin + 20 % reports.
- A confirmed move appears on the map within about 6–9 min.

**Alerts:** missing tag, gateway offline (heartbeat > 180 s, or LWT), low battery (flag, ≤ 3550 mV, or < 30 days
left), and TAMPER / REPLAY. The battery worklist estimates days left from the measured discharge trend (≥ 7 days of
data). Without enough data it uses the §9 model. That model reproduces the handoff table: 2,000 mAh, 120 s, 8 mC → 76 µA → 2.0 years.

**Provisioning:** `RTLS_TOKEN=… python tools/provision_tag.py --machine TST-0001`. This generates a random key,
registers it in the API before the commit, and assigns the tag to the machine.

## 5. Verification done in this package

| Check | Result |
|---|---|
| Backend unit tests (`cd server/backend && python -m unittest discover -s tests -t .`) | 17/17 pass: payload/HMAC, zone scoring, 3-window confirmation, hysteresis, single-reading immunity, UNCERTAIN/MISSING/GATEWAY_FAULT, replay/tamper, clock correction, battery model vs handoff §9.2 |
| API smoke test (all endpoints, role checks, validation) with a mocked DB pool | pass |
| Dashboard JS syntax (`node --check`), Python tools, Grafana JSON, shell scripts | pass |
| Shared C code (payload, parser, aggregator, JSON) compiled with `-Wall -Wextra -Wformat=2` | syntax/type clean |
| In-memory end-to-end simulation (100 × 60 m floor, 60 zones, 1 gateway/zone, 200 tags, 4 h, 70 moves, 15 % packet loss) | correct zone 98.7 % (σ = 4–6 dB), 98.2 % (σ = 8 dB); false relocations 0 / 1 / 14. This is an idealised radio model, **not** a substitute for the Phase 2–3 survey |

**Not run in this sandbox:** the ESP-IDF builds and hardware tests (no toolchain was available), runtime of the C
host tests (`tests/host/run.sh` needs a host libc; it also checks the C vector against Python), and PostgreSQL/Mosquitto
(no database or broker was available). Run these first:
1. `idf.py build` for both projects on ESP-IDF v5.3/v5.4. The Ethernet clock fields and NimBLE ext-adv names
   follow v5.3/5.4; small API renames are possible in other versions.
2. `sh tests/host/run.sh` (must print `C <-> Python payload/HMAC vector MATCH`).
3. Phase 1 gate: measure energy per wake with a PPK2 or Joulescope (target ≤ 8 mC, sleep ≤ 12 µA), and confirm that
   exactly 3 advertising events go out per wake with a sniffer.
4. `docker compose up`, `load_site.py`, then `simulate.py --tags 600` → check the map, relocation log and alerts.

## 6. Assumptions and open items
* The LiPo voltage→SoC table (`backend/app/battery.py`) and the energy model values (`.env`) are **assumptions** from
  handoff §9.1. Replace them with Phase 1 measurements.
* Tag keys are stored in `tags.key` (bytea). Restrict DB access. Grafana gets a column-level grant without the key.
  Consider pgcrypto/KMS for production.
* If a tag is re-flashed (NVS erased) its counter restarts. Re-provision it (new key resets the counter state) or call
  `POST /api/tags/{id}/reset-counter` and restart `ingest`.
* One ingest instance per site (replay state is in memory and seeded from the DB).
* Still open from the handoff: floor layouts (sets the gateway count), PoE port availability, IT approval for the VLAN
  and broker, the SIG company ID, and regulatory markets (NBTC + export).
