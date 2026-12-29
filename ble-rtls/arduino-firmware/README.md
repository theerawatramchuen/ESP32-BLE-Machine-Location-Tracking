# BLE Machine Location Tracking – Arduino firmware (Tag + Gateway)

Arduino rewrite of `tag-firmware/` and `gateway-firmware/` from the ESP-IDF package (handoff Rev. 2).
The **over-the-air payload, MQTT topics/JSON, GATT provisioning service and NVS keys are unchanged**, so
the server, dashboard, `provision_tag.py`, `simulate.py` and `make_gw_nvs.py` work as before.

```
rtls_tag/                 ESP32-C3 beacon tag sketch
  rtls_tag.ino            wake -> signed payload -> 3-event burst -> battery -> deep sleep
  tag_config.h/.cpp       all settings (was Kconfig) + NVS config/counter (Preferences)
  battery.cpp             divider + analogReadMilliVolts (calibrated), optional switched divider
  prov.cpp                registration mode: GATT server, LE SC + static passkey
  tag_ble.h               NimBLE ext-adv detection
  payload.c/.h            shared, unchanged (HMAC-SHA256 via mbedTLS in the core)
  platformio.ini          optional PlatformIO build
rtls_gateway/             ESP32 + LAN8720 gateway sketch
  rtls_gateway.ino        Ethernet, NTP, MQTT/TLS, 10 s batches, heartbeat, commands, OTA + rollback
  gw_config.h/.cpp        settings (was Kconfig) + per-gateway identity from NVS "gwcfg"
  ble_scan.cpp/.h         NimBLE passive scan, 100 % duty, duplicates on, double-buffered tables
  adv_parse/agg/json_min  shared, unchanged pure-C modules
  partitions.csv          Arduino-compatible OTA layout (NVS 0x9000/0x5000)
  tools/make_gw_nvs.py    per-gateway NVS image (NVS size updated to 0x5000)
tests/run_host_tests.sh   host test of the shared C code + C<->Python HMAC vector
```

## 1. Toolchain

| Item | Version |
|---|---|
| Arduino core | **arduino-esp32 3.x** (3.1 or newer). The gateway needs 3.x (`ETH.begin(type,…)`, `NetworkClientSecure`) |
| BLE library | **NimBLE-Arduino 2.x** (h2zero), *not* the built-in Bluedroid `BLE` library. It is smaller, boots faster, and supports `max_events`. Its `master` branch (3.x) renames the callback setters, so stay on 2.x |
| MQTT | **PubSubClient 2.8+** (knolleary), gateway only |

PlatformIO: each sketch folder has a `platformio.ini` that uses the `pioarduino` platform (core 3.x).

## 2. Tag (ESP32-C3-MINI-1(U)-N4X)

**Arduino IDE settings:** Board *ESP32C3 Dev Module*, CPU Frequency **80 MHz**, USB CDC On Boot **Disabled**,
Core Debug Level **None**, Partition Scheme *Default 4MB*. Flash through the USB-Serial/JTAG pads (GPIO18/19).

**Exact 3-event burst (important):** the ESP-IDF build used extended-advertising `max_events = 3`. In NimBLE-Arduino
this needs `CONFIG_BT_NIMBLE_EXT_ADV`:
* PlatformIO: already set in `platformio.ini`.
* Arduino IDE: in `libraries/NimBLE-Arduino/src/nimconfig.h`, uncomment `#define CONFIG_BT_NIMBLE_EXT_ADV 1`.

Without it, the sketch still builds. It then falls back to a time-limited legacy burst (≥ 3 events, occasionally 4).

All settings are in `tag_config.h`, and each one can be overridden with `-D`. The defaults match the IDF Kconfig:

| Setting | Default |
|---|---|
| `TAG_COMPANY_ID` | `0xFFFF` (test). Replace with your SIG ID in the tag, gateway and server |
| Interval default / min / max | 120 s / 60 s / 300 s, ±5 % jitter, × 3 when critical |
| Burst | 3 events, 20–30 ms apart, channels 37/38/39, +9 dBm |
| Battery thresholds | low 3550 mV, critical 3450 mV (loaded) |
| Pins | VBAT ADC GPIO3 (divider ratio ×2), divider enable −1 (none), reed GPIO5 (active low), LED GPIO10 |
| Provisioning | 60 s window, LE SC + passkey **246810 (change it)** |
| Counter | NVS high-water mark every 64 wakes |

**Behaviour** is the same as the IDF build: RTC-memory state; counter skip-ahead after a reset; cold-boot,
unprovisioned and unloaded flags; the loaded battery reading is taken after TX; registration mode on a held reed switch.

**Provisioning:** run `server/tools/provision_tag.py` unchanged. One difference: NimBLE-Arduino cannot return an ATT
error from a write callback. An invalid value (bad length or out of range) is therefore ignored, reported as
`"err":1` in the info characteristic, and the commit is refused. Re-enter registration mode to retry.

## 3. Gateway (Olimex ESP32-POE-ISO or WT32-ETH01)

**Arduino IDE:** Board *OLIMEX ESP32-PoE-ISO* (or *ESP32 Dev Module* for WT32-ETH01, with `#define GW_BOARD 2` in
`gw_config.h`). The `partitions.csv` in the sketch folder is used automatically. Install NimBLE-Arduino and PubSubClient.

Identity and certificates are in NVS, the same as before:
```
../server/tools/gen_certs.sh gateway gw-b1f1-a01
python tools/make_gw_nvs.py --gw-id gw-b1f1-a01 --site site1 --uri mqtts://rtls-mqtt.factory.local:8883 \
   --ca ca.crt --cert gw-b1f1-a01.crt --key gw-b1f1-a01.key --out gw.bin
esptool.py --chip esp32 write_flash 0x9000 gw.bin      # after uploading the sketch
```

| Function | Arduino implementation |
|---|---|
| Ethernet | `ETH.begin(ETH_PHY_LAN8720, addr, 23, 18, power, clk)`. Olimex: addr 0, power GPIO12, clock out GPIO17. WT32: addr 1, power GPIO16, clock in GPIO0 |
| Scan | NimBLE passive, interval = window = 50 ms, duplicate filter off, `maxResults 0` (callbacks only) |
| Batches | every 10 s, ≤ 50 tags/message, QoS 0 → `rtls/<site>/gw/<id>/tags` (same JSON as before, from the shared `agg.c`) |
| Heartbeat | every 60 s, retained → `…/status`, LWT `{"online":false}` (retained, QoS 1) |
| Commands | `…/<id>/cmd` and `…/all/cmd`: `ota` (https only), `reboot`, `heartbeat` |
| TLS | `NetworkClientSecure` with CA + per-gateway client cert/key. `mqtt://` is allowed for bench tests only |
| OTA | `HTTPUpdate` with the same CA/client cert. MQTT is disconnected during the download to free heap |
| Rollback | App-level: a new image must reach the broker within 10 min **and** 3 boots, otherwise the gateway boots the previous slot (`Update.rollBack()`). The bootloader rollback is also honoured (`verifyRollbackLater()`) |
| Watchdog | Scan restarts after 1 min with no adverts. The gateway reboots after 10 min |

Differences from the IDF build:
- PubSubClient publishes at QoS 0, so the heartbeat is now QoS 0 retained (TCP still delivers it reliably). The LWT is still QoS 1.
- The broker URI is parsed into host and port.
- The temperature field is `null` on the ESP32, the same as before.

## 4. Verification status

| Check | Result |
|---|---|
| Shared C modules (`payload.c`, `adv_parse.c`, `agg.c`, `json_min.c`) | Byte-identical to the IDF package, except a C++ guard added to `json_min.h`. The over-the-air and JSON formats are unchanged |
| Syntax/type check of all sketch files against API stubs (core 3.x, NimBLE-Arduino 2.x, PubSubClient), `-Wall -Wextra -Wformat=2`, tag with and without ext-adv | Clean |
| Real `arduino-cli`/PlatformIO compile, hardware tests | **Not run.** No internet or ESP32 toolchain was available in the build sandbox |

Run these first:
1. Compile both sketches and fix any small library-version renames.
2. `sh tests/run_host_tests.sh ../server/backend`. It must print `C <-> Python payload/HMAC vector MATCH`.
3. Use a BLE sniffer to confirm exactly 3 ADV_NONCONN_IND events per wake. Use nRF Connect to confirm the beacon decodes.
4. **Phase 1 energy gate (repeat it for Arduino):** measure with a PPK2 or Joulescope. Targets: ≤ 8 mC per wake, sleep ≤ 12 µA.
   The Arduino core's prebuilt bootloader keeps boot logging and image validation on deep-sleep wake. The IDF
   `sdkconfig` disabled these, so expect a longer wake. Measure it. If the gate fails, use the PlatformIO
   *arduino + espidf* hybrid with the original `sdkconfig.defaults`, or the ESP-IDF build.
5. Gateway: test with `simulate.py --tags 600` and real tags. Check heap in the heartbeat (`min_heap` > 30 kB),
   OTA success and failure, and rollback.

## 5. Migration notes
- Arduino's flash layout differs from the IDF build (Arduino always writes `boot_app0` to 0xe000). Erase the flash once
  when you move a device from IDF to Arduino. Then **re-provision tags**: a new key resets the server's counter state,
  or call `POST /api/tags/{id}/reset-counter`. Gateways need a new NVS image from `make_gw_nvs.py` (0x5000).
- Keep `TAG_COMPANY_ID` and `GW_TAG_COMPANY_ID` the same, and match the server `.env`.
