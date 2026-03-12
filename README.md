# NavPath — Autonomous Green Corridor System
**Hackathon Prototype v1.0**

> A decentralized, IoT-driven traffic preemption system that clears paths for emergency vehicles using NavIC satellite positioning, MQTT messaging, and real-time geo-fencing.

---

## Project Structure

```
NavPath/
├── firmware/
│   ├── ambulance_unit/
│   │   └── ambulance_unit.ino       ← Flash to ESP32 #1 (Ambulance)
│   ├── traffic_light_unit/
│   │   └── traffic_light_unit.ino   ← Flash to ESP32 #2 (Traffic Light)
│   └── arduino_libraries.txt        ← Required Arduino libraries
│
├── brain/
│   ├── navpath_brain.py             ← Run on your laptop (Python 3)
│   └── requirements.txt             ← Python dependencies
│
├── dashboard/
│   └── index.html                   ← Open in Chrome (no server needed)
│
├── docs/
│   └── README.md                    ← Full wiring + setup guide
│
└── README.md                        ← This file
```

---

## Quick Start

### 1. Install Python dependency
```bash
pip install -r brain/requirements.txt
```

### 2. Configure Wi-Fi credentials
Edit the top of both `.ino` files:
```cpp
const char* WIFI_SSID     = "YOUR_HOTSPOT_SSID";
const char* WIFI_PASSWORD = "YOUR_HOTSPOT_PASSWORD";
```

### 3. Set your traffic light coordinates in `brain/navpath_brain.py`
```python
"TL-001": TrafficLight(
    lat = 12.975860,   # ← Your GPS coordinates
    lon = 77.607521,
)
```

### 4. Flash, run, open
```bash
# Flash ambulance_unit.ino → ESP32 #1
# Flash traffic_light_unit.ino → ESP32 #2
python3 brain/navpath_brain.py
# Open dashboard/index.html in Chrome
```

### Demo without hardware
```bash
python3 brain/navpath_brain.py --simulate
```

---

## Tech Stack

| Layer | Component | Technology |
|-------|-----------|------------|
| 1 — Broadcaster | Ambulance ESP32 + L89HA GPS | C++ / Arduino, NavIC/GNSS |
| 2 — Brain | Python on laptop | Python 3, Haversine formula |
| 3 — Receiver | Traffic Light ESP32 | C++ / Arduino, MQTT |
| 4 — Dashboard | Browser | HTML/CSS/JS, MQTT.js |
| Transport | All layers | MQTT over Wi-Fi (HiveMQ) |

---

See `docs/README.md` for full wiring diagrams, troubleshooting, and production pitch notes.
