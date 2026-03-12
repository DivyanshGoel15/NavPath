# NavPath — Autonomous Green Corridor System
### Complete Setup & Deployment Guide

---

## Repository Structure

```
navpath/
├── ambulance_unit/
│   └── ambulance_unit.ino        ← Flash to Ambulance ESP32
├── traffic_light_unit/
│   └── traffic_light_unit.ino    ← Flash to Traffic Light ESP32
├── brain/
│   └── navpath_brain.py          ← Run on your laptop
└── dashboard/
    └── index.html                ← Open in any browser
```

---

## STEP 1 — Arduino IDE Setup

### Install Libraries (Tools → Manage Libraries)
| Library | Author | Version |
|---------|--------|---------|
| PubSubClient | Nick O'Leary | 2.8+ |
| ArduinoJson | Benoit Blanchon | 6.x |
| TinyGPSPlus | Mikal Hart | 1.0.3+ |

### Board Support
1. File → Preferences → Additional Board URLs:
   `https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json`
2. Tools → Board Manager → search "esp32" → Install **esp32 by Espressif**
3. Select: Tools → Board → **ESP32 Dev Module**
4. Tools → Upload Speed: **115200**

---

## STEP 2 — Wiring

### Ambulance Unit (ESP32 #1 + L89HA GPS)

```
L89HA Pin  →  ESP32 Pin
─────────────────────────
VCC        →  3.3V
GND        →  GND
TX         →  GPIO 16  (RX2)
RX         →  GPIO 17  (TX2)
```

> The L89HA operates at 3.3V logic — safe to connect directly to ESP32.

### Traffic Light Unit (ESP32 #2 + 6 LEDs)

```
ESP32 Pin  →  220Ω Resistor  →  LED  →  GND
─────────────────────────────────────────────
GPIO 25    →  220Ω  →  Green  LED  (Ambulance lane)
GPIO 26    →  220Ω  →  Yellow LED  (Ambulance lane)
GPIO 27    →  220Ω  →  Red    LED  (Ambulance lane)
GPIO 32    →  220Ω  →  Green  LED  (Cross traffic)
GPIO 33    →  220Ω  →  Yellow LED  (Cross traffic)
GPIO 14    →  220Ω  →  Red    LED  (Cross traffic)
GPIO 2     →  Built-in LED (status, no resistor needed)
```

**LED polarity:** Long leg (anode) → resistor → ESP32 pin. Short leg (cathode) → GND.

---

## STEP 3 — Configuration

### Both .ino files — edit the top section:
```cpp
const char* WIFI_SSID     = "YOUR_HOTSPOT_SSID";
const char* WIFI_PASSWORD = "YOUR_HOTSPOT_PASSWORD";
```

### navpath_brain.py — set your traffic light coordinates:
```python
"TL-001": TrafficLight(
    id   = "TL-001",
    name = "Your Intersection Name",
    lat  = 12.975860,   # ← Your actual GPS coordinates
    lon  = 77.607521,
),
```

**To find your traffic light's coordinates:**
1. Place the traffic light ESP32 where it will be for the demo
2. Open Google Maps on your phone, long-press the location → coordinates appear at bottom
3. Copy lat/lon into the Python script

---

## STEP 4 — Flash & Run

### Order of operations:
1. Flash `traffic_light_unit.ino` to ESP32 #2
2. Flash `ambulance_unit.ino` to ESP32 #1
3. Enable your phone's Wi-Fi hotspot
4. Power both ESP32s — they auto-connect and start
5. Run: `python3 brain/navpath_brain.py`
6. Open `dashboard/index.html` in Chrome

### Verify everything is working:
- Ambulance ESP32 Serial Monitor: should show GPS coordinates every second
- Traffic Light ESP32 Serial Monitor: should show `Subscribed to navpath/trafficlight/TL-001/cmd`
- Python brain terminal: should show incoming GPS messages
- Dashboard: should show live GPS data and traffic light state

---

## STEP 5 — Demo Mode (No Hardware)

To demo without physical hardware:
```bash
python3 brain/navpath_brain.py --simulate
```

This publishes a simulated ambulance starting 2km away and approaching the traffic light, triggering OVERRIDE at 1000m and RESUME after crossing.

---

## Troubleshooting

| Symptom | Fix |
|---------|-----|
| ESP32 won't connect to Wi-Fi | Check SSID/password, ensure hotspot is 2.4GHz |
| GPS shows NO FIX | Go outside or near a window. Wait 30–60s for cold start |
| MQTT not connecting | HiveMQ public broker can be slow — try `test.mosquitto.org` |
| No NMEA data from L89HA | Check RX/TX pins aren't swapped |
| Traffic light not responding | Check it's subscribed (Serial Monitor) |

---

## Production Pitch Notes (B2G Slides)

### Why NavIC (IRNSS)?
- Indigenous Indian satellite system (8 satellites over Indian subcontinent)
- ~5m accuracy (vs GPS ~10m) over India
- Government-preferred for sovereign infrastructure
- L89HA supports simultaneous GPS + GLONASS + NavIC

### Why LoRaWAN (Production)?
- Range: 5–15km per gateway
- Cost: Zero per-message (vs cellular SIM)
- India band: IN865 (865–867 MHz, license-free)
- Security: AES-128 encrypted at hardware level

### Scalability Math:
- 1 LoRaWAN gateway = covers ~10km radius
- Bangalore has ~50km diameter → 5 gateways = full city coverage
- Each gateway costs ~₹15,000. Total infrastructure: ~₹75,000 for full city

---

## MQTT Topic Map

```
navpath/ambulance/gps              ← Ambulance publishes GPS every 1s
navpath/ambulance/status           ← Ambulance online/offline heartbeat
navpath/trafficlight/TL-001/cmd    ← Brain publishes OVERRIDE/RESUME
navpath/trafficlight/TL-001/state  ← Traffic light publishes current state
navpath/trafficlight/TL-001/status ← Traffic light online/offline heartbeat
navpath/analytics                  ← Brain publishes processed data for dashboard
```

---

*NavPath · Hackathon Prototype v1.0*
