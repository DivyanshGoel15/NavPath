#!/usr/bin/env python3
"""
============================================================
 NavPath — Layer 2: CENTRAL BRAIN (Cloud Server)
 Run this on your laptop during the demo.

 What this does:
   - Subscribes to ambulance GPS data from MQTT
   - Holds a database of traffic light coordinates
   - Calculates real-time distance using the Haversine formula
   - Issues OVERRIDE command when ambulance < 1000m from a light
   - Issues RESUME command once ambulance passes the light
   - Logs all events to a timestamped CSV for post-demo analysis

 HOW TO RUN:
   pip install paho-mqtt

   python3 navpath_brain.py

   # With custom geo-fence radius (default 1000m):
   python3 navpath_brain.py --radius 500

   # Simulate GPS movement (no physical hardware needed):
   python3 navpath_brain.py --simulate

============================================================
"""

import json
import math
import time
import csv
import argparse
import threading
import signal
import sys
import os
from datetime import datetime
from dataclasses import dataclass, field
from typing import Dict, Optional, Tuple
import paho.mqtt.client as mqtt


# ──────────────────────────────────────────────
#  CONFIGURATION
# ──────────────────────────────────────────────

MQTT_BROKER    = "broker.hivemq.com"
MQTT_PORT      = 1883
MQTT_CLIENT_ID = "navpath_brain_01"

# Topics (must match ESP32 firmware)
TOPIC_AMB_GPS    = "navpath/ambulance/gps"
TOPIC_AMB_STATUS = "navpath/ambulance/status"

# Traffic light command topic template: fill in the TL ID
TOPIC_TL_CMD     = "navpath/trafficlight/{tl_id}/cmd"
TOPIC_TL_STATE   = "navpath/trafficlight/+/state"    # Wildcard subscribe
TOPIC_TL_STATUS  = "navpath/trafficlight/+/status"

# Analytics — publish processed data for the dashboard
TOPIC_ANALYTICS  = "navpath/analytics"

# Default geo-fence radius (meters)
DEFAULT_GEOFENCE_RADIUS_M = 1000.0

# How far past the intersection before we issue RESUME (meters)
# Prevents premature RESUME if ambulance briefly exits geo-fence
RESUME_HYSTERESIS_M = 50.0


# ──────────────────────────────────────────────
#  DATA MODELS
# ──────────────────────────────────────────────

@dataclass
class TrafficLight:
    id: str
    name: str
    lat: float
    lon: float
    override_active: bool = False
    last_distance_m: float = float('inf')
    override_count: int = 0
    last_override_time: Optional[float] = None


@dataclass
class AmbulancePosition:
    lat: float
    lon: float
    speed_kmh: float = 0.0
    heading: float = 0.0
    hdop: float = 99.9
    fix_valid: bool = False
    timestamp: float = field(default_factory=time.time)
    seq: int = 0


# ──────────────────────────────────────────────
#  HAVERSINE FORMULA
#  Calculates great-circle distance between two
#  points on Earth's surface (accounts for curvature)
# ──────────────────────────────────────────────

def haversine_distance(lat1: float, lon1: float,
                       lat2: float, lon2: float) -> float:
    """
    Returns distance in METERS between two GPS coordinates.

    The Haversine formula:
      a = sin²(Δlat/2) + cos(lat1)·cos(lat2)·sin²(Δlon/2)
      c = 2·atan2(√a, √(1−a))
      d = R·c

    Where R = 6,371,000 meters (Earth's mean radius)
    Accuracy: ~0.5% error (good enough for 1km geo-fence)
    """
    R = 6_371_000  # Earth radius in meters

    phi1    = math.radians(lat1)
    phi2    = math.radians(lat2)
    d_phi   = math.radians(lat2 - lat1)
    d_lambda = math.radians(lon2 - lon1)

    a = (math.sin(d_phi / 2) ** 2 +
         math.cos(phi1) * math.cos(phi2) * math.sin(d_lambda / 2) ** 2)

    c = 2 * math.atan2(math.sqrt(a), math.sqrt(1 - a))

    return R * c  # meters


def bearing_between(lat1: float, lon1: float,
                    lat2: float, lon2: float) -> float:
    """Returns initial bearing in degrees (0=North, 90=East)."""
    phi1    = math.radians(lat1)
    phi2    = math.radians(lat2)
    d_lambda = math.radians(lon2 - lon1)

    x = math.sin(d_lambda) * math.cos(phi2)
    y = (math.cos(phi1) * math.sin(phi2) -
         math.sin(phi1) * math.cos(phi2) * math.cos(d_lambda))

    bearing = math.degrees(math.atan2(x, y))
    return (bearing + 360) % 360


# ──────────────────────────────────────────────
#  TRAFFIC LIGHT DATABASE
#  Replace these with your actual prototype coordinates.
#  You can use Google Maps or your phone's GPS app to
#  find the exact lat/lon of where you place the TL unit.
# ──────────────────────────────────────────────

TRAFFIC_LIGHTS: Dict[str, TrafficLight] = {
    "TL-001": TrafficLight(
        id   = "TL-001",
        name = "MG Road & Brigade Road Junction",
        lat  = 12.975860,  # ← REPLACE with your actual traffic light location
        lon  = 77.607521,
    ),
    # Add more intersections here for a multi-light demo:
    # "TL-002": TrafficLight(
    #     id   = "TL-002",
    #     name = "Residency Road Junction",
    #     lat  = 12.971598,
    #     lon  = 77.604423,
    # ),
}


# ──────────────────────────────────────────────
#  NAVPATH BRAIN
# ──────────────────────────────────────────────

class NavPathBrain:

    def __init__(self, geofence_radius: float = DEFAULT_GEOFENCE_RADIUS_M,
                 simulate: bool = False):
        self.geofence_radius = geofence_radius
        self.simulate        = simulate
        self.ambulance: Optional[AmbulancePosition] = None
        self.traffic_lights  = TRAFFIC_LIGHTS
        self.running         = True
        self.event_log       = []

        # CSV log file
        self.csv_filename = f"navpath_events_{datetime.now().strftime('%Y%m%d_%H%M%S')}.csv"
        self._init_csv()

        # MQTT client
        self.client = mqtt.Client(client_id=MQTT_CLIENT_ID)
        self.client.on_connect    = self._on_connect
        self.client.on_message    = self._on_message
        self.client.on_disconnect = self._on_disconnect

        # Stats
        self.gps_messages_received = 0
        self.overrides_issued      = 0
        self.resumes_issued        = 0
        self.start_time            = time.time()

        print("\n╔══════════════════════════════════════╗")
        print("║   NavPath — Central Brain (Python)   ║")
        print("║   Layer 2: Geo-fence Engine          ║")
        print("╚══════════════════════════════════════╝\n")
        print(f"  Geo-fence radius : {geofence_radius}m")
        print(f"  Resume hysteresis: {RESUME_HYSTERESIS_M}m")
        print(f"  Traffic lights   : {len(self.traffic_lights)}")
        print(f"  Simulation mode  : {'YES' if simulate else 'NO'}")
        print(f"  Event log        : {self.csv_filename}\n")

    # ── CSV Logging ──────────────────────────────

    def _init_csv(self):
        with open(self.csv_filename, 'w', newline='') as f:
            writer = csv.writer(f)
            writer.writerow([
                'timestamp', 'event_type', 'tl_id', 'tl_name',
                'amb_lat', 'amb_lon', 'amb_speed_kmh',
                'distance_m', 'geofence_radius_m', 'notes'
            ])

    def _log_event(self, event_type: str, tl: TrafficLight,
                   amb: AmbulancePosition, distance: float, notes: str = ""):
        row = [
            datetime.now().isoformat(),
            event_type,
            tl.id,
            tl.name,
            f"{amb.lat:.8f}" if amb else "",
            f"{amb.lon:.8f}" if amb else "",
            f"{amb.speed_kmh:.1f}" if amb else "",
            f"{distance:.1f}",
            self.geofence_radius,
            notes
        ]
        with open(self.csv_filename, 'a', newline='') as f:
            csv.writer(f).writerow(row)
        self.event_log.append(row)

    # ── MQTT Handlers ─────────────────────────────

    def _on_connect(self, client, userdata, flags, rc):
        if rc == 0:
            print(f"[MQTT] Connected to {MQTT_BROKER}:{MQTT_PORT}")
            # Subscribe to all relevant topics
            client.subscribe(TOPIC_AMB_GPS)
            client.subscribe(TOPIC_AMB_STATUS)
            client.subscribe(TOPIC_TL_STATE)
            client.subscribe(TOPIC_TL_STATUS)
            print(f"[MQTT] Subscribed to ambulance GPS and traffic light state topics")
        else:
            print(f"[MQTT] Connection failed with code {rc}")

    def _on_disconnect(self, client, userdata, rc):
        if rc != 0:
            print(f"[MQTT] Unexpected disconnect (rc={rc}) — will auto-reconnect")

    def _on_message(self, client, userdata, msg):
        topic   = msg.topic
        payload = msg.payload.decode('utf-8', errors='replace')

        try:
            if topic == TOPIC_AMB_GPS:
                self._handle_gps_update(payload)

            elif topic == TOPIC_AMB_STATUS:
                data = json.loads(payload)
                print(f"[AMB] Status: {data.get('status', '?')}")

            elif topic.startswith("navpath/trafficlight/") and topic.endswith("/state"):
                tl_id = topic.split("/")[2]
                data  = json.loads(payload)
                print(f"[TL] {tl_id} state report: {data.get('state', '?')} "
                      f"(override={data.get('override', '?')})")

        except json.JSONDecodeError as e:
            print(f"[MQTT] JSON parse error on '{topic}': {e} — payload: {payload[:100]}")
        except Exception as e:
            print(f"[MQTT] Error handling message on '{topic}': {e}")

    # ── GPS Processing ────────────────────────────

    def _handle_gps_update(self, payload: str):
        data = json.loads(payload)
        self.gps_messages_received += 1

        # Parse ambulance position
        lat = data.get('lat')
        lon = data.get('lon')

        if lat is None or lon is None:
            # No fix yet
            if self.gps_messages_received % 10 == 0:  # Log every 10 messages
                print(f"[GPS] seq={data.get('seq', '?')} — No fix (sats={data.get('sats', 0)})")
            return

        self.ambulance = AmbulancePosition(
            lat       = float(lat),
            lon       = float(lon),
            speed_kmh = float(data.get('spd_kmh', 0) or 0),
            heading   = float(data.get('hdg', 0) or 0),
            hdop      = float(data.get('hdop', 99) or 99),
            fix_valid = bool(data.get('fix', 0)),
            timestamp = time.time(),
            seq       = int(data.get('seq', 0))
        )

        print(f"[GPS] seq={self.ambulance.seq:5d} | "
              f"lat={self.ambulance.lat:.6f} lon={self.ambulance.lon:.6f} | "
              f"spd={self.ambulance.speed_kmh:.1f}km/h | "
              f"hdop={self.ambulance.hdop:.1f} | "
              f"fix={'✓' if self.ambulance.fix_valid else '✗'}")

        # Process geo-fence logic
        self._evaluate_geofences()

        # Publish analytics for dashboard
        self._publish_analytics()

    # ── Geo-fence Engine ──────────────────────────

    def _evaluate_geofences(self):
        """
        Core logic: for each traffic light, calculate distance from ambulance.
        Issue OVERRIDE if inside radius, RESUME if moved beyond radius + hysteresis.
        """
        if self.ambulance is None:
            return

        for tl_id, tl in self.traffic_lights.items():
            distance = haversine_distance(
                self.ambulance.lat, self.ambulance.lon,
                tl.lat, tl.lon
            )

            prev_distance = tl.last_distance_m
            tl.last_distance_m = distance

            approaching = distance < prev_distance  # Are we getting closer?

            # ── OVERRIDE: ambulance is within geo-fence ──
            if distance <= self.geofence_radius and not tl.override_active:
                bearing = bearing_between(
                    self.ambulance.lat, self.ambulance.lon,
                    tl.lat, tl.lon
                )
                print(f"\n{'='*60}")
                print(f"  🚨 OVERRIDE → {tl.id} ({tl.name})")
                print(f"  Distance : {distance:.0f}m  (threshold: {self.geofence_radius:.0f}m)")
                print(f"  Bearing  : {bearing:.0f}°")
                print(f"  Amb speed: {self.ambulance.speed_kmh:.1f} km/h")
                if self.ambulance.speed_kmh > 0:
                    eta_s = distance / (self.ambulance.speed_kmh / 3.6)
                    print(f"  ETA      : {eta_s:.0f}s ({eta_s/60:.1f} min)")
                print(f"{'='*60}\n")

                self._send_command(tl, "OVERRIDE")
                tl.override_active   = True
                tl.override_count   += 1
                tl.last_override_time = time.time()
                self.overrides_issued += 1

                self._log_event("OVERRIDE", tl, self.ambulance, distance,
                    f"bearing={bearing:.0f}deg approaching={approaching}")

            # ── RESUME: ambulance has passed the intersection ──
            # We require distance > geofence_radius + hysteresis to avoid
            # flapping if the ambulance slows at the intersection
            elif (distance > self.geofence_radius + RESUME_HYSTERESIS_M
                  and tl.override_active):

                time_in_override = (
                    time.time() - tl.last_override_time
                    if tl.last_override_time else 0
                )
                print(f"\n{'='*60}")
                print(f"  ✅ RESUME → {tl.id} ({tl.name})")
                print(f"  Distance      : {distance:.0f}m  (cleared radius)")
                print(f"  Override held : {time_in_override:.1f}s")
                print(f"  Total overrides this session: {tl.override_count}")
                print(f"{'='*60}\n")

                self._send_command(tl, "RESUME")
                tl.override_active = False
                self.resumes_issued += 1

                self._log_event("RESUME", tl, self.ambulance, distance,
                    f"override_duration={time_in_override:.1f}s")

            else:
                # Normal status log (every 5 seconds equivalent)
                if self.gps_messages_received % 5 == 0:
                    status = "ACTIVE OVERRIDE" if tl.override_active else "monitoring"
                    print(f"  [{tl.id}] {distance:.0f}m — {status}")

    # ── Send MQTT Command ─────────────────────────

    def _send_command(self, tl: TrafficLight, cmd: str):
        topic = TOPIC_TL_CMD.format(tl_id=tl.id)
        payload = json.dumps({
            "cmd"  : cmd,
            "tl_id": tl.id,
            "ts"   : time.time(),
            "from" : "navpath_brain"
        })
        result = self.client.publish(topic, payload, qos=1)
        print(f"[MQTT] → Published '{cmd}' to '{topic}' (mid={result.mid})")

    # ── Analytics Publisher ───────────────────────

    def _publish_analytics(self):
        """Publish rich analytics payload for the dashboard."""
        if self.ambulance is None:
            return

        tl_data = []
        for tl_id, tl in self.traffic_lights.items():
            tl_data.append({
                "id"            : tl.id,
                "name"          : tl.name,
                "lat"           : tl.lat,
                "lon"           : tl.lon,
                "distance_m"    : round(tl.last_distance_m, 1),
                "override_active": tl.override_active,
                "override_count" : tl.override_count,
            })

        payload = {
            "ts"         : time.time(),
            "uptime_s"   : round(time.time() - self.start_time, 1),
            "gps_count"  : self.gps_messages_received,
            "overrides"  : self.overrides_issued,
            "resumes"    : self.resumes_issued,
            "ambulance"  : {
                "lat"     : self.ambulance.lat,
                "lon"     : self.ambulance.lon,
                "speed"   : round(self.ambulance.speed_kmh, 1),
                "heading" : round(self.ambulance.heading, 1),
                "fix"     : self.ambulance.fix_valid,
                "hdop"    : round(self.ambulance.hdop, 2),
                "seq"     : self.ambulance.seq,
            },
            "traffic_lights": tl_data,
            "geofence_m"    : self.geofence_radius,
        }

        self.client.publish(TOPIC_ANALYTICS, json.dumps(payload))

    # ── GPS Simulator (for testing without hardware) ──

    def _run_simulator(self):
        """
        Simulates an ambulance approaching and passing TL-001.
        Publishes fake GPS data to the same MQTT topic the real
        ambulance would use. Run this instead of real hardware.
        """
        print("\n[SIM] Starting GPS simulation — ambulance approaching TL-001")
        tl = list(self.traffic_lights.values())[0]

        # Start 2km north of the traffic light
        sim_lat = tl.lat + 0.018  # ~2km north
        sim_lon = tl.lon
        step    = 0.0001  # ~11m per step (moving south toward the light)
        seq     = 0

        while self.running:
            seq += 1
            sim_lat -= step  # Move south

            # Calculate simulated speed
            dist = haversine_distance(sim_lat, sim_lon, tl.lat, tl.lon)
            speed = 60.0 if dist > 200 else 30.0  # Slow down near intersection

            payload = json.dumps({
                "unit"   : "AMB-SIM",
                "ts"     : int(time.time() * 1000),
                "seq"    : seq,
                "fix"    : 1,
                "sats"   : 12,
                "lat"    : round(sim_lat, 8),
                "lon"    : round(sim_lon, 8),
                "alt"    : 920.0,
                "spd_kmh": speed,
                "hdg"    : 180.0,  # Heading south
                "hdop"   : 0.9,
            })

            self.client.publish(TOPIC_AMB_GPS, payload)
            print(f"[SIM] seq={seq:4d} | lat={sim_lat:.6f} | dist_to_TL={dist:.0f}m")

            # Reset and loop after passing the light by 500m
            if sim_lat < tl.lat - 0.0045:
                print("\n[SIM] Ambulance has passed. Resetting simulation in 5s...\n")
                time.sleep(5)
                sim_lat = tl.lat + 0.018
                seq = 0

            time.sleep(1.0)

    # ── Main Run ──────────────────────────────────

    def run(self):
        # Connect MQTT
        print(f"[MQTT] Connecting to {MQTT_BROKER}:{MQTT_PORT}...")
        self.client.connect(MQTT_BROKER, MQTT_PORT, keepalive=30)
        self.client.loop_start()  # Background thread for MQTT

        # Wait for connection
        time.sleep(2)

        # Start simulator in background thread if requested
        if self.simulate:
            sim_thread = threading.Thread(target=self._run_simulator, daemon=True)
            sim_thread.start()

        # Print status every 30 seconds
        def status_printer():
            while self.running:
                time.sleep(30)
                if not self.running:
                    break
                uptime = time.time() - self.start_time
                print(f"\n[STATUS] Uptime={uptime:.0f}s | "
                      f"GPS msgs={self.gps_messages_received} | "
                      f"Overrides={self.overrides_issued} | "
                      f"Resumes={self.resumes_issued}\n")

        status_thread = threading.Thread(target=status_printer, daemon=True)
        status_thread.start()

        print(f"\n[NavPath] Brain is running. Press Ctrl+C to stop.\n")

        try:
            while self.running:
                time.sleep(0.1)
        except KeyboardInterrupt:
            self.shutdown()

    def shutdown(self):
        print("\n\n[NavPath] Shutting down brain...")
        self.running = False

        # Resume all active overrides before disconnect
        for tl_id, tl in self.traffic_lights.items():
            if tl.override_active:
                print(f"  Clearing override on {tl_id}...")
                self._send_command(tl, "RESUME")
                time.sleep(0.5)

        self.client.loop_stop()
        self.client.disconnect()

        print(f"\n[NavPath] Session summary:")
        print(f"  GPS messages processed : {self.gps_messages_received}")
        print(f"  Overrides issued       : {self.overrides_issued}")
        print(f"  Resumes issued         : {self.resumes_issued}")
        print(f"  Event log saved to     : {self.csv_filename}")
        print(f"\nGoodbye.\n")
        sys.exit(0)


# ──────────────────────────────────────────────
#  ENTRY POINT
# ──────────────────────────────────────────────

if __name__ == "__main__":
    parser = argparse.ArgumentParser(
        description="NavPath Central Brain — Autonomous Green Corridor System"
    )
    parser.add_argument(
        "--radius", type=float, default=DEFAULT_GEOFENCE_RADIUS_M,
        help=f"Geo-fence radius in meters (default: {DEFAULT_GEOFENCE_RADIUS_M})"
    )
    parser.add_argument(
        "--simulate", action="store_true",
        help="Run built-in GPS simulator (no hardware needed)"
    )
    args = parser.parse_args()

    brain = NavPathBrain(geofence_radius=args.radius, simulate=args.simulate)

    # Handle Ctrl+C gracefully
    signal.signal(signal.SIGINT,  lambda s, f: brain.shutdown())
    signal.signal(signal.SIGTERM, lambda s, f: brain.shutdown())

    brain.run()
