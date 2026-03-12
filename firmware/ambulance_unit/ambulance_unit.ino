/**
 * ============================================================
 *  NavPath — Layer 1: AMBULANCE UNIT (Broadcaster)
 *  Hardware: ESP32 + 7Semi L89HA Multi-GNSS Module
 *
 *  What this does:
 *    - Reads NavIC/GPS NMEA sentences from the L89HA via UART
 *    - Parses GGA/RMC sentences for lat/lon/speed/fix quality
 *    - Packages data as a JSON payload every 1 second
 *    - Publishes to MQTT broker over Wi-Fi
 *
 *  WIRING (L89HA → ESP32):
 *    L89HA TX  → ESP32 GPIO16 (RX2)
 *    L89HA RX  → ESP32 GPIO17 (TX2)
 *    L89HA VCC → 3.3V
 *    L89HA GND → GND
 *
 *  DEPENDENCIES (install via Arduino Library Manager):
 *    - PubSubClient  by Nick O'Leary  (v2.8+)
 *    - ArduinoJson   by Benoit Blanchon (v6+)
 *    - TinyGPSPlus   by Mikal Hart     (v1.0.3+)
 * ============================================================
 */

#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <TinyGPSPlus.h>
#include <HardwareSerial.h>

// ──────────────────────────────────────────────
//  CONFIGURATION — Edit these before flashing
// ──────────────────────────────────────────────

// Wi-Fi credentials (your phone hotspot)
const char* WIFI_SSID     = "YOUR_HOTSPOT_SSID";
const char* WIFI_PASSWORD = "YOUR_HOTSPOT_PASSWORD";

// MQTT broker — using HiveMQ public broker (free, no account needed)
const char* MQTT_BROKER   = "broker.hivemq.com";
const int   MQTT_PORT     = 1883;
const char* MQTT_CLIENT_ID = "navpath_ambulance_01";  // Must be unique

// MQTT Topics (keep in sync with Python brain + dashboard)
const char* TOPIC_GPS      = "navpath/ambulance/gps";      // We publish here
const char* TOPIC_STATUS   = "navpath/ambulance/status";   // We publish heartbeat here

// GPS Serial pins on ESP32
#define GPS_RX_PIN 16   // ESP32 RX2 ← L89HA TX
#define GPS_TX_PIN 17   // ESP32 TX2 → L89HA RX
#define GPS_BAUD   9600 // L89HA default baud rate

// Publish interval
#define PUBLISH_INTERVAL_MS 1000

// Status LED (built-in LED on most ESP32 dev boards)
#define LED_PIN 2

// ──────────────────────────────────────────────
//  Globals
// ──────────────────────────────────────────────

HardwareSerial gpsSerial(2);   // UART2
TinyGPSPlus    gps;
WiFiClient     wifiClient;
PubSubClient   mqttClient(wifiClient);

unsigned long lastPublishTime = 0;
unsigned long bootTime        = 0;
uint32_t      publishCount    = 0;
bool          overrideActive  = false;

// ──────────────────────────────────────────────
//  Wi-Fi Connection
// ──────────────────────────────────────────────

void connectWiFi() {
  Serial.printf("\n[WiFi] Connecting to '%s'", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
    if (++attempts > 40) {
      Serial.println("\n[WiFi] FAILED — rebooting in 5s");
      delay(5000);
      ESP.restart();
    }
  }
  Serial.printf("\n[WiFi] Connected! IP: %s\n", WiFi.localIP().toString().c_str());
}

// ──────────────────────────────────────────────
//  MQTT Connection
// ──────────────────────────────────────────────

void connectMQTT() {
  while (!mqttClient.connected()) {
    Serial.printf("[MQTT] Connecting as '%s'...", MQTT_CLIENT_ID);

    // Last-will message — broker sends this if we disconnect unexpectedly
    String lwt = "{\"status\":\"OFFLINE\",\"unit\":\"ambulance\"}";

    if (mqttClient.connect(MQTT_CLIENT_ID,
                           nullptr, nullptr,                    // no auth on public broker
                           TOPIC_STATUS, 0, true,              // LWT topic, QoS, retain
                           lwt.c_str())) {
      Serial.println(" connected!");

      // Announce we're online
      mqttClient.publish(TOPIC_STATUS,
        "{\"status\":\"ONLINE\",\"unit\":\"ambulance\",\"version\":\"1.0\"}",
        true);  // retained = true so dashboard sees it on connect

    } else {
      Serial.printf(" failed (rc=%d), retrying in 3s\n", mqttClient.state());
      delay(3000);
    }
  }
}

// ──────────────────────────────────────────────
//  MQTT Callback (inbound messages — optional)
// ──────────────────────────────────────────────

void mqttCallback(char* topic, byte* payload, unsigned int length) {
  // Ambulance unit mostly just broadcasts, but we can receive ACKs here
  String msg = "";
  for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];
  Serial.printf("[MQTT] Received on '%s': %s\n", topic, msg.c_str());
}

// ──────────────────────────────────────────────
//  Build & Publish GPS Payload
// ──────────────────────────────────────────────

void publishGPSData() {
  // ── Build JSON document (128 bytes is plenty for this payload) ──
  StaticJsonDocument<256> doc;

  doc["unit"]      = "AMB-01";
  doc["ts"]        = millis();       // milliseconds since boot (use NTP in production)
  doc["seq"]       = ++publishCount;

  // GPS fix quality: 0=no fix, 1=GPS, 2=DGPS, 6=NavIC (as reported by L89HA)
  doc["fix"]       = (int)gps.location.isValid();
  doc["sats"]      = gps.satellites.isValid() ? gps.satellites.value() : 0;

  if (gps.location.isValid()) {
    doc["lat"]     = serialized(String(gps.location.lat(), 8));  // 8 decimal places ≈ 1mm
    doc["lon"]     = serialized(String(gps.location.lng(), 8));
    doc["alt"]     = gps.altitude.isValid()  ? gps.altitude.meters()  : 0.0;
    doc["spd_kmh"] = gps.speed.isValid()     ? gps.speed.kmph()       : 0.0;
    doc["hdg"]     = gps.course.isValid()    ? gps.course.deg()       : 0.0;
    doc["hdop"]    = gps.hdop.isValid()      ? gps.hdop.hdop()        : 99.9;
  } else {
    // Send nulls so the Python brain & dashboard can show "searching"
    doc["lat"]     = nullptr;
    doc["lon"]     = nullptr;
    doc["alt"]     = nullptr;
    doc["spd_kmh"] = nullptr;
    doc["hdg"]     = nullptr;
    doc["hdop"]    = nullptr;
  }

  // Serialize to string
  char payload[256];
  size_t len = serializeJson(doc, payload);

  // Publish (QoS 0 — fire and forget, fastest)
  bool ok = mqttClient.publish(TOPIC_GPS, payload, len);

  // Debug output
  Serial.printf("[GPS] seq=%lu fix=%s lat=%.6f lon=%.6f spd=%.1f sats=%d → MQTT %s\n",
    publishCount,
    gps.location.isValid() ? "YES" : "NO",
    gps.location.isValid() ? gps.location.lat() : 0.0,
    gps.location.isValid() ? gps.location.lng() : 0.0,
    gps.speed.isValid()    ? gps.speed.kmph()   : 0.0,
    gps.satellites.isValid() ? gps.satellites.value() : 0,
    ok ? "OK" : "FAIL"
  );

  // Blink LED to show activity
  digitalWrite(LED_PIN, HIGH);
  delay(50);
  digitalWrite(LED_PIN, LOW);
}

// ──────────────────────────────────────────────
//  Setup
// ──────────────────────────────────────────────

void setup() {
  Serial.begin(115200);
  delay(500);

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  Serial.println("\n╔══════════════════════════════╗");
  Serial.println("║   NavPath — Ambulance Unit   ║");
  Serial.println("║   Layer 1: GPS Broadcaster   ║");
  Serial.println("╚══════════════════════════════╝\n");

  // Start GPS serial (L89HA)
  gpsSerial.begin(GPS_BAUD, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
  Serial.printf("[GPS] L89HA serial started on RX=%d TX=%d at %d baud\n",
                GPS_RX_PIN, GPS_TX_PIN, GPS_BAUD);

  // ── Optional: send NavIC-enabling PMTK command to L89HA ──
  // The L89HA supports NavIC (IRNSS) constellation.
  // PMTK353 enables: GPS=1, GLONASS=1, GALILEO=0, BEIDOU=0, NAVIC=1
  delay(1000);
  gpsSerial.println("$PMTK353,1,1,0,0,1*2B");  // Enable GPS + GLONASS + NavIC
  delay(100);
  // Set update rate to 1Hz (matches our publish interval)
  gpsSerial.println("$PMTK220,1000*1F");
  Serial.println("[GPS] NavIC constellation enabled, 1Hz update rate set");

  // Connect networking
  connectWiFi();

  mqttClient.setServer(MQTT_BROKER, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setKeepAlive(15);
  mqttClient.setBufferSize(512);

  connectMQTT();

  bootTime = millis();
  Serial.println("\n[NavPath] Ambulance unit ready. Broadcasting...\n");
}

// ──────────────────────────────────────────────
//  Main Loop
// ──────────────────────────────────────────────

void loop() {
  // Maintain connections
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[WiFi] Connection lost — reconnecting...");
    connectWiFi();
  }

  if (!mqttClient.connected()) {
    connectMQTT();
  }

  mqttClient.loop();  // Process inbound MQTT messages & keep-alive

  // Feed all available GPS bytes to TinyGPSPlus parser
  while (gpsSerial.available() > 0) {
    char c = gpsSerial.read();
    gps.encode(c);
  }

  // Publish at our fixed interval
  unsigned long now = millis();
  if (now - lastPublishTime >= PUBLISH_INTERVAL_MS) {
    lastPublishTime = now;
    publishGPSData();

    // Warn if GPS sentences are coming in but no valid fix yet
    if (gps.charsProcessed() < 10 && now - bootTime > 10000) {
      Serial.println("[GPS] WARNING: No NMEA data received — check wiring!");
    }
  }
}
