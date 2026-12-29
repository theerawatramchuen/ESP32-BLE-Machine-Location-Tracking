# Master Handoff Prompt: ESP32 BLE Machine Location Tracking System

## Project: Battery-Powered ESP32 BLE Machine Location Tracking System

This document consolidates the agreed requirements for engineering handoff.

### 1. Project Objective
Develop a **low-cost, battery-powered ESP32 Bluetooth Low Energy (BLE) machine location tracking system** for semiconductor production floors. Automatically identify the latest location of production machines and display location status on a centralized web dashboard, updated at least every 15 minutes. Support future deployment across hundreds or thousands of machines.

### 2. Mandatory Requirements
| Parameter | Requirement |
|---|---|
| Main controller | ESP32-C3 preferred |
| Wireless technology | Bluetooth Low Energy (BLE) |
| Network architecture | BLE Mesh or BLE beacon with fixed gateways |
| Installation | Near the machine tower light |
| Power | **Battery only, mandatory** |
| Machine power dependency | **None** |
| Operating condition | Works when machine is running, idle, or completely shut down |
| BLE reporting interval | Initially every 30–60 seconds |
| Dashboard update interval | Maximum 15 minutes |
| Battery life target | Minimum 2–3 years |
| Location method | BLE signal strength (RSSI) |
| Location accuracy | Determine during feasibility testing |
| Dashboard | Web-based production floor map |
| Hardware | Custom low-power PCB |
| Scale | Hundreds or thousands of machines |

### 3. Proposed System Architecture
**Machine BLE Tag → Fixed BLE Gateways → Factory Network → Central Server → Web Dashboard**

Prioritize low cost per machine, long battery life, reliable BLE coverage in metal-heavy production environments, simple installation and maintenance, and expansion across production floors. Evaluate BLE Mesh against BLE beacon plus fixed gateways; select based on cost, power, reliability, and scalability. BLE Mesh by itself does not determine physical location.

### 4. Machine BLE Device Requirements
Develop a compact battery-powered tag with:
- ESP32-C3 BLE controller.
- Replaceable primary lithium battery.
- Low-power power-management circuit.
- Battery voltage monitoring.
- BLE antenna suitable for installation near metal equipment.
- Custom PCB, plastic enclosure, and nonmetallic mounting bracket near tower light.

Device functions:
- Broadcast unique machine ID and battery status.
- Use deep sleep between transmissions.
- Automatically resume after reset.
- Operate without machine power.
- Require minimal maintenance and support secure registration.

### 5. BLE Gateway Requirements
- Continuously scan nearby machine tags.
- Capture machine ID, RSSI, and detection timestamp.
- Forward data to central server; support multiple tags.
- Use Ethernet where practical, Wi-Fi as an alternative.
- Operate on external power and report gateway health.
- Determine gateway spacing through production-floor measurements.

### 6. Location Tracking Requirements
Evaluate:
1. Nearest-gateway detection.
2. RSSI-based zone identification.
3. RSSI fingerprinting.
4. Multiple-gateway position estimation.

Prioritize reliable zone identification before precise coordinates. Distinguish known location, movement, uncertain location, missing tag, and gateway failure. Do not report relocation based on one unstable signal reading.

### 7. Web Dashboard Requirements
- Production floor map and machine search.
- Building, floor, area, zone, latest detection timestamp.
- Location and relocation history.
- Battery level and low-battery alerts.
- Missing-device alerts and gateway online/offline status.
- Location confidence indicator.
- Refresh location information at least every 15 minutes.

**Machine operating status is outside the initial scope.** BLE tracks machine location, not running or stopped state.

### 8. Software Architecture
| Function | Preferred technology |
|---|---|
| ESP32 firmware | ESP-IDF |
| Wireless | BLE advertising or BLE Mesh |
| Gateway communication | MQTT |
| Message broker | Eclipse Mosquitto |
| Backend | Python FastAPI |
| Database | PostgreSQL |
| Dashboard | Grafana or custom web app |
| Deployment | Docker |

Include secure communication, device registration, data validation, and system health monitoring.

### 9. Battery Optimization
Analyze deep-sleep current, BLE transmit current and duration, advertising interval, battery measurement, regulator losses, self-discharge, operating temperature, capacity, and replacement interval. Compare CR2477 and primary lithium AA options. Calculate realistic life for multiple transmission intervals. **Target at least 2–3 years without replacement.**

### 10. Development and Validation Plan
1. **Technical feasibility:** Build ESP32 tags, test communication, measure current.
2. **Production floor coverage:** Temporary gateways, RSSI survey, metal interference, antenna placement.
3. **Location algorithm:** Zone identification, stability, movement detection.
4. **Dashboard:** Backend, database, map, alerts.
5. **Production pilot:** Approximately 20 tags and initially 4–6 gateways; validate over several weeks.
6. **Hardware optimization:** Custom PCB, battery life, cost, mass deployment readiness.

### 11. Initial Performance Targets
| Parameter | Proposed target |
|---|---|
| Detection within 15 minutes | ≥99% |
| Correct zone identification | ≥95% |
| Dashboard update | ≤15 minutes |
| Battery life | ≥2 years |
| Gateway availability | ≥99% |
| Missing-tag notification | Within 30 minutes |
| Machine power dependency | Zero |

These are proposed targets requiring pilot validation.

### 12. Required Engineering Deliverables
1. Complete system architecture.
2. Hardware selection with manufacturer part numbers.
3. BLE tag schematic and power-management circuit.
4. Bill of materials and estimated unit costs.
5. Detailed battery-life calculations.
6. Firmware design for BLE advertising, deep sleep, identification, battery reporting.
7. Gateway hardware and firmware design.
8. Location algorithm and implementation.
9. Database schema for machines, gateways, locations, events.
10. Dashboard layout and key functions.
11. Coverage, accuracy, reliability, battery validation tests.
12. Pilot and scaling deployment plan.
13. Cost analysis for 100, 500, and 1,000 machines.
14. Technical risks and mitigations.

### 13. Engineering Priorities
1. Battery operation independent of machine status.
2. Reliable machine location detection.
3. Minimum 2–3 years battery life.
4. Low cost per machine.
5. Easy tower-light-area installation.
6. Reliable 15-minute dashboard updates.
7. Simple maintenance and battery replacement.
8. Scaling across multiple production floors.

### 14. Instructions for Engineering AI Assistant
Act as an experienced embedded-system, BLE wireless-network, and industrial IoT engineer. Develop a practical production-ready solution. Use real components and manufacturer part numbers; compare architectures; explain trade-offs; calculate power realistically; consider industrial interference and metal; prioritize low cost; distinguish verified specifications from assumptions; provide schematics, firmware examples, and tests as appropriate. Do not assume BLE Mesh provides location, do not use machine power, and do not add machine operating-status monitoring to the initial scope. Ask only for missing information that materially affects design.

**Final goal:** A reliable, low-cost, battery-powered BLE location tracking system for hundreds or thousands of semiconductor production machines with minimal maintenance.

---

## Handoff Notes
**Confirmed:** Battery-only operation; independent of machine running/shutdown state; installation near tower light; dashboard updates every 15 minutes.

**Still open:** Machine count; required accuracy; floor dimensions/layout; BLE Mesh versus beacon architecture; final battery and enclosure.
