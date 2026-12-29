# Master Handoff (Rev. 2): ESP32 BLE Machine Location Tracking System

**Revision:** 2.0 (supersedes Rev. 1)
**Date:** 29 Dec 2026
**Change summary:** Includes the project owner's decisions (max 600 machines per floor, 10 m zone accuracy, ESP32 + small LiPo, no cleanroom/battery restrictions). Fixes the battery-chemistry conflict from Rev. 1. Settles the architecture as BLE beacon + fixed gateways. Adds the battery-life model, security, gateway sizing and acceptance definitions.

---

## 0. Decision Log

| # | Topic | Decision | Status |
|---|---|---|---|
| D1 | Machines per production floor | **Max 600** | Confirmed by owner |
| D2 | Location accuracy | **10 m zone** (zone identification, not coordinates) | Confirmed by owner |
| D3 | Network architecture | **BLE beacon tags + fixed powered gateways.** BLE Mesh not used. | Recommended default; owner to confirm |
| D4 | Tag controller and battery | **ESP32-C3 + small rechargeable LiPo (1-cell, 3.7 V nominal)** | Confirmed by owner; capacity set by §9 |
| D5 | Cleanroom / lithium battery restrictions | **No constraints** | Confirmed by owner |
| D6 | Machine operating status | Out of scope | Unchanged |
| D7 | Machine power | Not used, under any condition | Unchanged |

**Why D3:** BLE Mesh relay nodes must listen continuously, which battery tags cannot afford. Mesh also does not give physical location. Beacon tags only transmit, while mains/PoE-powered gateways do all the listening. This is the lowest-power and lowest-cost option.

---

## 1. Project Objective
Build a low-cost, battery-powered ESP32-C3 BLE tag system that finds the latest **10 m zone** of every production machine on semiconductor production floors (up to **600 machines per floor**, several floors). Results are shown on a web dashboard updated at least every **15 minutes**. The tag must work whether the machine is running, idle or shut down, and must not draw any machine power.

## 2. Mandatory Requirements

| Parameter | Requirement |
|---|---|
| Main controller | ESP32-C3 (module: ESP32-C3-MINI-1-N4X or -1U-N4X; pre-certified RF module) |
| Wireless | Bluetooth LE 5, non-connectable advertising (beacon) |
| Architecture | Beacon tags → fixed gateways (Ethernet/PoE preferred) |
| Installation | Near machine tower light, non-metallic bracket |
| Power | **Single-cell LiPo, battery only** |
| Machine power dependency | **None** |
| Operating condition | Machine running, idle or fully shut down |
| Tag wake / report interval | **Default 120 s**, configurable 60–300 s, final value set by pilot (§9) |
| Advertising per wake | Burst of 3 advertising events (all 3 channels each), non-connectable |
| Dashboard update | ≤ 15 minutes |
| Battery life | **≥ 2 years per charge** (target 3 years) |
| Location method | RSSI, zone-based with temporal filtering |
| Location accuracy | **Correct 10 m zone** |
| Scale | ≤ 600 tags per floor, multiple floors, ≥ 1,000 tags system-wide |

## 3. System Architecture

```
[ESP32-C3 LiPo tag] --BLE adv--> [Fixed BLE gateways (PoE)] --MQTT/TLS--> [Mosquitto]
                                                                             |
                                    [FastAPI ingest + location engine] <------+
                                                 |
                                    [PostgreSQL + TimescaleDB]
                                                 |
                          [Custom web floor-map app]  +  [Grafana: system health]
```

- Tags only transmit; no connections or pairing in normal operation.
- Each gateway scans continuously and sends **batched summaries** (e.g. every 10 s) per tag: count, max/median RSSI, first/last seen, counter, battery mV.
- The location engine runs server-side, so the algorithm can change without touching tags.

## 4. Machine BLE Tag Requirements

### 4.1 Hardware
| Block | Requirement / recommended part (verify datasheets before freeze) |
|---|---|
| MCU/radio | ESP32-C3-MINI-1-N4X (PCB antenna) or ESP32-C3-MINI-1U-N4X (external antenna). Supply range **3.0–3.6 V** |
| Battery | 1-cell LiPo, **1,500–2,000 mAh recommended** (see §9; ≤ 1,000 mAh fails 2 years unless interval ≥ 180 s). Must have **built-in protection PCM** with low quiescent current (≤ 3 µA target) |
| Regulator | TI **TPS7A0233** (3.3 V LDO, **25 nA** typ Iq, 200 mA, dropout 270 mV max at 200 mA). LiPo 4.2 V → 3.3 V. Usable battery cut-off ≈ 3.45–3.5 V |
| Bulk capacitance | ≥ 10 µF + 0.1 µF at VDD3P3 (per Espressif HW guidelines), plus ≥ 100 µF low-leakage capacitor to absorb TX/boot peaks on an aged cell |
| Battery monitoring | Switched divider (P-MOSFET or high-side switch, enabled only during measurement) **or** high-value divider (e.g. 2 × 1 MΩ + 100 nF). Measure after TX burst (loaded voltage) |
| Brown-out / reset | Use the ESP32-C3 internal BOD, or a supervisor with ~3.0 V threshold (per Espressif recommendation for slowly rising/falling supplies) |
| Charging | **Option A (recommended): swap packs** charged in a central multi-bay charger; tag has a JST-PH 2-pin connector and no charger. **Option B:** on-board USB-C charging (e.g. Microchip MCP73831, 4.2 V CC/CV). Check its reverse leakage when unplugged. |
| Programming | Tag-Connect or pogo pads for USB-Serial/JTAG (GPIO18/19); no USB connector needed for Option A |
| Indicators | No permanent LED. One LED may blink only on boot/registration |
| Enclosure | PC or ABS, IP54, ≥ 10–20 mm standoff between antenna and metal, tool-less battery door |
| Mount | Non-metallic bracket/strap or VHB tape at tower-light pole; antenna facing away from metal, toward ceiling/gateways |

### 4.2 Firmware Functions (ESP-IDF, NimBLE)
- Timer wake from deep sleep → minimal init → BLE advertise burst → deep sleep. Boot/BLE init time is the **main battery cost** and must be minimised:
  - Disable boot log (`CONFIG_BOOTLOADER_LOG_LEVEL_NONE`, `CONFIG_LOG_DEFAULT_LEVEL_NONE`).
  - Skip image validation on deep-sleep wake (`CONFIG_BOOTLOADER_SKIP_VALIDATE_IN_DEEP_SLEEP`).
  - Use the NimBLE host, controller-only init where possible, no Wi-Fi stack linked.
  - Store state in RTC memory (counter, battery history).
  - Set CPU frequency as low as BLE allows.
- **Experiment in Phase 1:** light-sleep with the BLE controller kept running (with 32.768 kHz crystal) vs deep-sleep reboot. Choose by measured energy per report.
- Payload (manufacturer-specific data, ≤ 31 bytes):
  `company ID | ver | tag ID (32-bit) | counter (24/32-bit) | battery mV (8-bit, scaled) | flags | truncated HMAC (4 bytes)`
- Resumes automatically after reset or battery swap; the counter continues from a value stored in NVS every N wakes.
- Low-battery flag at a configurable threshold (default 3.55 V loaded). Below the critical threshold (default 3.45 V) the tag lengthens its interval to save the remaining charge.
- **Registration mode:** a magnet/reed switch or button held at power-up makes the tag connectable for 60 s for provisioning (machine ID mapping and key injection), then it returns to beacon mode.

## 5. BLE Gateway Requirements
- Recommended hardware: ESP32 + Ethernet (e.g. Olimex ESP32-POE-ISO or WT32-ETH01) or a commercial industrial BLE-to-MQTT gateway. Evaluate both in Phase 1.
- Powered by PoE (preferred) or 5 V adapter. No battery.
- Continuous passive scan, 100% duty cycle, duplicate filter disabled.
- Publishes per-tag batched summaries every 10 s over **MQTT over TLS** (Mosquitto, per-gateway client certificate).
- NTP time sync; heartbeat every 60 s (uptime, scan count, CPU temp, firmware version, IP).
- OTA firmware update for gateways.
- Load per floor: 600 tags at a 120 s interval × 3 events = **15 advertising events/s** per floor. One ESP32 gateway can scan this easily.

### 5.1 Gateway Sizing for 10 m Zones
- Rule of thumb: **one gateway per 10 m × 10 m zone** to start (1 gateway per ~100 m²). The pilot RSSI survey decides whether one gateway per 2 zones (~10 × 20 m) is enough.
- Example: a 100 m × 60 m floor gives 60 zones, so **30–60 gateways**.
- Mount gateways at ceiling or upper rack height in a regular grid, with clear sight lines to tower lights where possible.
- Each tag must be heard by **≥ 3 gateways** at RSSI ≥ −90 dBm (to verify in the survey).

## 6. Location Tracking Requirements
Methods to evaluate in Phase 3, in order:
1. Strongest-gateway zone (baseline).
2. Weighted top-N gateway zone (RSSI-weighted).
3. RSSI fingerprinting per zone (if 1–2 miss the 95% target).
4. Coordinate estimation: not required for initial scope.

Rules:
- Filter per tag per gateway over a sliding window (default 5 min, median RSSI).
- **Relocation** is confirmed only when a new zone wins for **≥ 3 consecutive windows** (hysteresis ≥ 4 dB).
- States: `KNOWN`, `MOVING` (zone changing, not yet confirmed), `UNCERTAIN` (top-2 zones within 3 dB, or < 2 gateways hearing the tag), `MISSING` (no packets ≥ 30 min), `GATEWAY_FAULT` (tag missing while its usual gateways are offline).
- Confidence score (0–100) = f(number of gateways, RSSI margin top-1 vs top-2, packet count in window).
- A single packet reading never triggers relocation.

## 7. Web Dashboard Requirements
- **Custom web app** (e.g. React + Leaflet/SVG floor plans) for maps, search and history. **Grafana** for gateway and system health.
- Machine search (ID, name, area); floor map with zone overlay and tag markers.
- Per machine: building, floor, area, zone, last detection time, confidence, battery %, location history and relocation log.
- Alerts: low battery (with estimated days remaining), missing tag (≤ 30 min), gateway offline (≤ 5 min), tag tamper/replay detected.
- Bulk view: battery replacement/charging worklist sorted by days remaining.
- Refresh ≤ 15 minutes (live updates preferred, e.g. 60 s).

## 8. Software Architecture

| Function | Technology |
|---|---|
| Tag firmware | ESP-IDF + NimBLE |
| Gateway firmware | ESP-IDF (or vendor firmware if commercial gateway chosen) |
| Transport | MQTT over TLS, Eclipse Mosquitto |
| Backend | Python FastAPI (ingest worker + REST API) |
| Database | PostgreSQL + TimescaleDB (raw RSSI hypertable, 30–90-day retention; zone events kept permanently) |
| Dashboard | Custom web app + Grafana (health) |
| Deployment | Docker Compose (pilot) → Kubernetes or Docker Swarm (multi-floor) |

### 8.1 Security
- Per-tag 128-bit key injected at registration. Payload carries a monotonic counter and a truncated HMAC-SHA256 (4 bytes).
- Server rejects bad MACs and old/repeated counters (replay protection) and raises tamper alerts.
- Gateways authenticate with X.509 client certificates; MQTT ACL per gateway.
- Dashboard: SSO/LDAP with roles (viewer, maintenance, admin).
- Factory network: gateways on a dedicated VLAN, outbound only to broker.

### 8.2 Core Data Model (minimum)
`machines`, `tags` (key, hw rev, battery type, install date), `tag_machine_map` (history), `gateways` (position, zone, status), `zones` (polygon, floor), `rssi_samples` (hypertable), `location_state` (current), `location_events`, `battery_readings`, `alerts`, `maintenance_log`.

## 9. Battery Analysis (LiPo)

### 9.1 Model Assumptions (to replace with measurements in Phase 1)
- Sleep floor ≈ **9 µA**: ESP32-C3 deep sleep 5 µA (datasheet typical) + TPS7A02 0.025 µA + protection PCM ~3 µA (assumed) + ~1 µA leakage/divider.
- Energy per wake (boot + BLE init + 3-event advertising burst), three cases:
  - Best: 150 ms × 20 mA avg = **3 mC**
  - Typical: 200 ms × 40 mA avg = **8 mC**
  - Worst: 400 ms × 40 mA avg = **16 mC**
- Usable capacity **85%** (LDO cut-off ~3.45–3.5 V).
- LiPo self-discharge **2% per month** of remaining charge (typical published range 1–5%/month; higher with heat).

### 9.2 Estimated Life per Charge (years)

| Interval | Case | Avg current | 500 mAh | 1,000 mAh | 2,000 mAh |
|---|---|---|---|---|---|
| 30 s | Best | 109 µA | 0.4 | 0.8 | 1.5 |
| 30 s | Typical | 276 µA | 0.2 | 0.3 | 0.7 |
| 60 s | Best | 59 µA | 0.8 | 1.4 | 2.4 |
| 60 s | Typical | 142 µA | 0.3 | 0.6 | 1.2 |
| 120 s | Best | 34 µA | 1.2 | 2.2 | 3.6 |
| 120 s | Typical | 76 µA | 0.6 | 1.1 | 2.0 |
| 120 s | Worst | 142 µA | 0.3 | 0.6 | 1.2 |
| 180 s | Best | 26 µA | 1.6 | 2.7 | 4.3 |
| 180 s | Typical | 53 µA | 0.8 | 1.5 | 2.6 |
| 300 s | Best | 19 µA | 2.0 | 3.3 | 5.2 |
| 300 s | Typical | 36 µA | 1.2 | 2.1 | 3.5 |
| 300 s | Worst | 62 µA | 0.7 | 1.3 | 2.3 |

### 9.3 Conclusions
1. **A 30–60 s interval cannot meet 2 years** on any practical small LiPo. Rev. 1's 30–60 s interval is withdrawn.
2. **Baseline design: 2,000 mAh LiPo + 120–180 s interval.** This reaches 2.0–4.3 years in the typical-to-best cases.
3. A 1,000 mAh LiPo meets 2 years only if measured energy per wake is near the best case and the interval is ≥ 120–180 s.
4. A 120 s interval still gives **7 reports per 15 min** (180 s gives 5), each with 3 advertising events on 3 channels heard by ≥ 3 gateways. This is ample margin for ≥ 99% detection within 15 min.
5. **Go/no-go gate (end of Phase 1):** measured energy per wake ≤ 8 mC. If it is higher, change to light-sleep firmware, a longer interval, a larger cell, or reconsider the MCU.
6. LiPo is rechargeable: plan a **charging/swap cycle every ~2 years per tag** (≈ 300 tag services per floor per year at 600 tags). Avoid installing near heat sources (self-discharge roughly doubles per +10 °C).

## 10. Development and Validation Plan

| Phase | Content | Exit criteria |
|---|---|---|
| 1. Feasibility (4–6 wk) | Build 5–10 tags on dev hardware with bare module; measure energy per wake with Joulescope or Nordic PPK2; deep-sleep vs light-sleep firmware; 2 gateway candidates | Energy per wake ≤ 8 mC; sleep ≤ 12 µA; gateway receives ≥ 600 simulated tags |
| 2. Floor coverage | Temporary gateways on a 10 m grid over one area; RSSI survey at tower-light heights; antenna orientation tests near metal | ≥ 3 gateways hear each tag position at ≥ −90 dBm |
| 3. Location algorithm | Replay survey data; tune window/hysteresis; deliberate machine-move tests | ≥ 95% correct zone; no false relocation from single readings |
| 4. Backend & dashboard | Ingest, DB, location engine, map, alerts, security | End-to-end latency ≤ 15 min; alerts working |
| 5. Pilot | ~20 tags, 4–6 gateways (one area), several weeks | Targets in §11 met |
| 6. Hardware optimisation | Custom PCB, enclosure, battery-pack sourcing, production test jig, cost-down | Mass-deployment ready |
| 7. Floor roll-out | Up to 600 tags + gateways per floor | §11 targets at floor scale |

## 11. Performance Targets and Definitions

| Parameter | Target | Measured as |
|---|---|---|
| Detection within 15 min | ≥ 99% | Share of (tag × 15-min window) pairs with ≥ 1 valid packet, over ≥ 4 weeks |
| Correct zone | ≥ 95% | Share of audited tag positions where reported 10 m zone = true zone (≥ 200 audits) |
| False relocation | ≤ 1 per 100 tag-weeks | Relocation events not matching a real move |
| Dashboard update | ≤ 15 min | Packet received → map updated |
| Battery life per charge | ≥ 2 years (target 3) | Projected from pilot battery curve + Phase 1 energy data |
| Gateway availability | ≥ 99% | Heartbeat-based |
| Missing-tag alert | ≤ 30 min | Last packet → alert raised |
| Machine power dependency | Zero | Design review |

## 12. Required Engineering Deliverables
1. Complete system architecture (beacon + gateway, per §3).
2. Hardware selection with manufacturer part numbers (tag, LiPo pack with PCM, gateway, PoE switch).
3. Tag schematic: LiPo → protection → TPS7A0233 → ESP32-C3-MINI-1, switched battery divider, BOD, registration input, bulk capacitance.
4. BOM and unit costs for tag and gateway.
5. Battery-life calculation updated with **measured** Phase 1 data (replacing §9.2 assumptions).
6. Tag firmware: fast-boot, advertising burst, payload/HMAC, battery reporting, registration mode.
7. Gateway hardware and firmware (scan, batching, MQTT/TLS, heartbeat, OTA).
8. Location algorithm and implementation (§6).
9. Database schema (§8.2).
10. Dashboard layout and functions (§7).
11. Test procedures: current/energy, coverage, zone accuracy, reliability, battery ageing.
12. Pilot and scale-out plan (per floor of 600 machines).
13. Cost analysis for **100, 600 (one floor), and 1,000+ machines**, including gateways, network ports, servers, chargers, spare packs and labour.
14. Battery service plan: charging/swap logistics, spare-pack stock, LiPo end-of-life (≈ capacity fade).
15. Regulatory: confirm module certification covers target markets (Thailand NBTC + export markets).
16. Technical risks and mitigations (§13).

## 13. Key Risks and Mitigations

| Risk | Impact | Mitigation |
|---|---|---|
| ESP32-C3 wake energy higher than assumed | Battery < 2 years | Phase 1 go/no-go gate; light-sleep firmware; longer interval; 2,000 mAh cell; MCU fallback study |
| LiPo self-discharge / ageing | Shorter life, capacity fade | Quality cells with datasheet self-discharge spec; low-Iq PCM; keep away from heat; track battery curve per tag |
| LiPo voltage 4.2 V > ESP32-C3 max 3.6 V | Device damage | LDO is mandatory; never connect LiPo directly to VDD |
| Metal reflections / multipath | Wrong zone | Dense gateway grid, temporal filtering, hysteresis, fingerprinting fallback |
| 2.4 GHz congestion (Wi-Fi, other BLE) | Packet loss | Burst advertising, multiple gateways, channel-occupancy survey |
| Antenna detuning near metal | Short range | Standoff ≥ 10–20 mm, in-enclosure tuning, consider -1U + external antenna |
| Spoofed / replayed beacons | False locations | HMAC + counter (§8.1) |
| Battery service load at scale | Ops cost | Swap-pack model, dashboard worklist, staggered install dates |
| Gateway or network outage | False "missing" alerts | `GATEWAY_FAULT` state, gateway heartbeat, PoE UPS |

## 14. Engineering Priorities
1. Battery operation independent of machine status.
2. Reliable 10 m zone detection.
3. ≥ 2 years per LiPo charge.
4. Low cost per machine.
5. Easy tower-light installation and fast battery swap.
6. Reliable ≤ 15-minute dashboard updates.
7. Scalable to multiple floors of 600 machines.

## 15. Instructions for the Engineering AI Assistant
Act as an experienced embedded-system, BLE and industrial-IoT engineer. Design to the decisions in §0. Use real components with manufacturer part numbers. Separate **verified datasheet values** from **assumptions**, and replace §9 assumptions with measurements as soon as available. Calculate power realistically, including boot/init energy, self-discharge, protection-circuit and regulator losses. Consider metal and 2.4 GHz interference. Do not use machine power, do not add machine-status monitoring, and do not rely on BLE Mesh for location. Ask only for information that materially changes the design.

---

## Handoff Notes

**Confirmed:** Battery-only; independent of machine state; tower-light installation; ≤ 15-min dashboard; ≤ 600 machines per floor; 10 m zone accuracy; ESP32-C3 + LiPo; no cleanroom/battery restrictions.

**Recommended, awaiting confirmation:** Beacon + fixed gateway architecture (D3); 120 s default interval; 2,000 mAh LiPo; swap-pack charging model.

**Still open:** Floor dimensions/layouts (sets gateway count); number of floors/buildings; PoE port availability; factory IT security approval for gateway VLAN and MQTT broker; target markets for regulatory approval.

**References used for verified figures:**
- Espressif ESP32-C3-MINI-1 datasheet: operating voltage 3.0–3.6 V — https://documentation.espressif.com/esp32-c3-mini-1_datasheet_en.pdf
- Espressif ESP32-C3 hardware design guidelines (10 µF bulk cap, ~3.0 V supervisor) — https://docs.espressif.com/projects/esp-hardware-design-guidelines/en/latest/esp32c3/schematic-checklist.html
- ESP32-C3 deep sleep 5 µA (datasheet figure, as reported) — https://www.wavtron.in/blog/esp32-deep-sleep-battery-life
- TI TPS7A02: 25 nA Iq, 1.5–6.0 V input, 200 mA, 270 mV max dropout — https://www.ti.com/product/TPS7A02
- Li-ion self-discharge 1–2%/month + protection circuit — https://batteryuniversity.com/article/bu-802b-what-does-elevated-self-discharge-do/
- Espressif current-measurement guide (Joulescope / PPK2) — https://docs.espressif.com/projects/esp-idf/en/stable/esp32c3/api-guides/current-consumption-measurement-modules.html
