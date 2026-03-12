/**
 * ============================================================
 *  NavPath — Layer 3: TRAFFIC LIGHT UNIT (Receiver)
 *  Hardware: ESP32 + 6 LEDs (2R, 2Y, 2G) + resistors
 *
 *  What this does:
 *    - Runs a normal Red → Green → Yellow traffic light cycle
 *    - Listens to MQTT broker for OVERRIDE / RESUME commands
 *    - On OVERRIDE: freezes cross-traffic red, sets ambulance lane GREEN
 *    - On RESUME: returns to normal timed cycle
 *
 *  LED WIRING (all through 220-330 ohm resistors to GND):
 *    ── Ambulance Lane (North-South) ──
 *    GPIO25 → 220Ω → Green  LED (Ambulance lane GO)
 *    GPIO26 → 220Ω → Yellow LED (Ambulance lane CAUTION)
 *    GPIO27 → 220Ω → Red    LED (Ambulance lane STOP)
 *
 *    ── Cross Traffic Lane (East-West) ──
 *    GPIO32 → 220Ω → Green  LED (Cross lane GO)
 *    GPIO33 → 220Ω → Yellow LED (Cross lane CAUTION)
 *    GPIO14 → 220Ω → Red    LED (Cross lane STOP)
 *
 *  STATUS LED:
 *    GPIO2  → Built-in LED (blinks on MQTT activity)
 *
 *  DEPENDENCIES:
 *    - PubSubClient  by Nick O'Leary  (v2.8+)
 *    - ArduinoJson   by Benoit Blanchon (v6+)
 * ============================================================
 */

#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>

// ──────────────────────────────────────────────
//  CONFIGURATION — Must match ambulance_unit.ino
// ──────────────────────────────────────────────

const char* WIFI_SSID     = "YOUR_HOTSPOT_SSID";
const char* WIFI_PASSWORD = "YOUR_HOTSPOT_PASSWORD";

const char* MQTT_BROKER   = "broker.hivemq.com";
const int   MQTT_PORT     = 1883;
const char* MQTT_CLIENT_ID = "navpath_trafficlight_01";

// Topics (must match Python brain)
const char* TOPIC_COMMAND  = "navpath/trafficlight/TL-001/cmd";    // We subscribe
const char* TOPIC_STATE    = "navpath/trafficlight/TL-001/state";  // We publish state
const char* TOPIC_STATUS   = "navpath/trafficlight/TL-001/status"; // Heartbeat

// ──────────────────────────────────────────────
//  PIN DEFINITIONS
// ──────────────────────────────────────────────

// Ambulance Lane (North–South)
#define AMB_GREEN  25
#define AMB_YELLOW 26
#define AMB_RED    27

// Cross Traffic Lane (East–West)
#define CROSS_GREEN  32
#define CROSS_YELLOW 33
#define CROSS_RED    14

// Status LED
#define STATUS_LED 2

// ──────────────────────────────────────────────
//  TRAFFIC LIGHT TIMING (milliseconds)
// ──────────────────────────────────────────────

#define AMB_GREEN_DURATION    8000   // 8s — ambulance lane green
#define AMB_YELLOW_DURATION   2000   // 2s — transition
#define CROSS_GREEN_DURATION  8000   // 8s — cross traffic green
#define CROSS_YELLOW_DURATION 2000   // 2s — transition

// ──────────────────────────────────────────────
//  State Machine
// ──────────────────────────────────────────────

enum TrafficState {
  STATE_AMB_GREEN,      // Ambulance lane: GREEN  | Cross: RED
  STATE_AMB_YELLOW,     // Ambulance lane: YELLOW | Cross: RED
  STATE_CROSS_GREEN,    // Ambulance lane: RED    | Cross: GREEN
  STATE_CROSS_YELLOW,   // Ambulance lane: RED    | Cross: YELLOW
  STATE_OVERRIDE        // EMERGENCY: Amb GREEN   | Cross: RED (frozen)
};

const char* stateNames[] = {
  "AMB_GREEN", "AMB_YELLOW", "CROSS_GREEN", "CROSS_YELLOW", "OVERRIDE"
};

TrafficState currentState     = STATE_AMB_GREEN;
TrafficState preOverrideState = STATE_AMB_GREEN;  // Resume from here
unsigned long stateStartTime  = 0;
bool          overrideActive  = false;

WiFiClient   wifiClient;
PubSubClient mqttClient(wifiClient);

// ──────────────────────────────────────────────
//  LED Control Helpers
// ──────────────────────────────────────────────

void setAllOff() {
  digitalWrite(AMB_GREEN,   LOW);
  digitalWrite(AMB_YELLOW,  LOW);
  digitalWrite(AMB_RED,     LOW);
  digitalWrite(CROSS_GREEN, LOW);
  digitalWrite(CROSS_YELLOW,LOW);
  digitalWrite(CROSS_RED,   LOW);
}

void applyState(TrafficState s) {
  setAllOff();
  switch (s) {
    case STATE_AMB_GREEN:
      digitalWrite(AMB_GREEN,  HIGH);
      digitalWrite(CROSS_RED,  HIGH);
      break;

    case STATE_AMB_YELLOW:
      digitalWrite(AMB_YELLOW, HIGH);
      digitalWrite(CROSS_RED,  HIGH);
      break;

    case STATE_CROSS_GREEN:
      digitalWrite(AMB_RED,    HIGH);
      digitalWrite(CROSS_GREEN,HIGH);
      break;

    case STATE_CROSS_YELLOW:
      digitalWrite(AMB_RED,    HIGH);
      digitalWrite(CROSS_YELLOW,HIGH);
      break;

    case STATE_OVERRIDE:
      // Emergency: ambulance gets green, cross traffic hard red
      digitalWrite(AMB_GREEN,  HIGH);
      digitalWrite(CROSS_RED,  HIGH);
      // Flash status LED to visually indicate emergency mode
      break;
  }
}

// ──────────────────────────────────────────────
//  Publish Current State to MQTT
// ──────────────────────────────────────────────

void publishState() {
  StaticJsonDocument<128> doc;
  doc["unit"]     = "TL-001";
  doc["state"]    = stateNames[currentState];
  doc["override"] = overrideActive;
  doc["ts"]       = millis();

  char buf[128];
  serializeJson(doc, buf);
  mqttClient.publish(TOPIC_STATE, buf, true);  // retained

  Serial.printf("[TL] State → %s (override=%s)\n",
    stateNames[currentState], overrideActive ? "YES" : "NO");
}

// ──────────────────────────────────────────────
//  State Transition
// ──────────────────────────────────────────────

void transitionTo(TrafficState newState) {
  currentState  = newState;
  stateStartTime = millis();
  applyState(newState);
  publishState();
}

// ──────────────────────────────────────────────
//  MQTT Callback — This is where the magic happens
// ──────────────────────────────────────────────

void mqttCallback(char* topic, byte* payload, unsigned int length) {
  char msg[64] = {0};
  memcpy(msg, payload, min((unsigned int)63, length));

  // Blink status LED
  digitalWrite(STATUS_LED, HIGH);
  delay(30);
  digitalWrite(STATUS_LED, LOW);

  Serial.printf("[MQTT] ← '%s': %s\n", topic, msg);

  // Parse command
  StaticJsonDocument<128> doc;
  DeserializationError err = deserializeJson(doc, msg);

  const char* cmd = nullptr;
  if (!err && doc.containsKey("cmd")) {
    cmd = doc["cmd"];
  } else {
    // Also accept plain string commands for simplicity
    cmd = msg;
  }

  if (strcmp(cmd, "OVERRIDE") == 0) {
    // ── EMERGENCY OVERRIDE ──
    if (!overrideActive) {
      Serial.println("[TL] *** OVERRIDE ACTIVATED — Ambulance approaching! ***");
      preOverrideState = currentState;   // Remember where we were
      overrideActive   = true;
      transitionTo(STATE_OVERRIDE);
    }

  } else if (strcmp(cmd, "RESUME") == 0) {
    // ── RESUME NORMAL OPERATION ──
    if (overrideActive) {
      Serial.println("[TL] *** OVERRIDE CLEARED — Resuming normal cycle ***");
      overrideActive = false;
      // Resume from where we were (avoids jarring phase jump)
      transitionTo(preOverrideState);
    }
  }
}

// ──────────────────────────────────────────────
//  Normal Traffic Cycle (non-override)
// ──────────────────────────────────────────────

void updateNormalCycle() {
  unsigned long elapsed = millis() - stateStartTime;

  switch (currentState) {
    case STATE_AMB_GREEN:
      if (elapsed >= AMB_GREEN_DURATION)
        transitionTo(STATE_AMB_YELLOW);
      break;

    case STATE_AMB_YELLOW:
      if (elapsed >= AMB_YELLOW_DURATION)
        transitionTo(STATE_CROSS_GREEN);
      break;

    case STATE_CROSS_GREEN:
      if (elapsed >= CROSS_GREEN_DURATION)
        transitionTo(STATE_CROSS_YELLOW);
      break;

    case STATE_CROSS_YELLOW:
      if (elapsed >= CROSS_YELLOW_DURATION)
        transitionTo(STATE_AMB_GREEN);
      break;

    default:
      break;
  }
}

// ──────────────────────────────────────────────
//  Override Heartbeat — Flash status LED
// ──────────────────────────────────────────────

unsigned long lastOverrideFlash = 0;
bool flashState = false;

void updateOverrideIndicator() {
  if (!overrideActive) return;
  unsigned long now = millis();
  if (now - lastOverrideFlash > 300) {  // Flash every 300ms
    lastOverrideFlash = now;
    flashState = !flashState;
    digitalWrite(STATUS_LED, flashState ? HIGH : LOW);
  }
}

// ──────────────────────────────────────────────
//  Wi-Fi & MQTT Setup
// ──────────────────────────────────────────────

void connectWiFi() {
  Serial.printf("[WiFi] Connecting to '%s'", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.printf("\n[WiFi] Connected! IP: %s\n", WiFi.localIP().toString().c_str());
}

void connectMQTT() {
  while (!mqttClient.connected()) {
    Serial.printf("[MQTT] Connecting as '%s'...", MQTT_CLIENT_ID);

    String lwt = "{\"status\":\"OFFLINE\",\"unit\":\"TL-001\"}";
    if (mqttClient.connect(MQTT_CLIENT_ID,
                           nullptr, nullptr,
                           TOPIC_STATUS, 0, true,
                           lwt.c_str())) {
      Serial.println(" connected!");

      // Subscribe to command topic
      mqttClient.subscribe(TOPIC_COMMAND);
      Serial.printf("[MQTT] Subscribed to '%s'\n", TOPIC_COMMAND);

      // Announce online
      mqttClient.publish(TOPIC_STATUS,
        "{\"status\":\"ONLINE\",\"unit\":\"TL-001\",\"version\":\"1.0\"}",
        true);

    } else {
      Serial.printf(" failed (rc=%d), retrying in 3s\n", mqttClient.state());
      delay(3000);
    }
  }
}

// ──────────────────────────────────────────────
//  Setup
// ──────────────────────────────────────────────

void setup() {
  Serial.begin(115200);
  delay(500);

  // Init all LED pins as outputs
  int pins[] = {AMB_GREEN, AMB_YELLOW, AMB_RED,
                CROSS_GREEN, CROSS_YELLOW, CROSS_RED, STATUS_LED};
  for (int p : pins) {
    pinMode(p, OUTPUT);
    digitalWrite(p, LOW);
  }

  Serial.println("\n╔══════════════════════════════╗");
  Serial.println("║  NavPath — Traffic Light     ║");
  Serial.println("║  Layer 3: Command Receiver   ║");
  Serial.println("╚══════════════════════════════╝\n");

  // Startup self-test: light all LEDs for 1 second
  Serial.println("[TL] Self-test — all LEDs ON");
  for (int p : pins) digitalWrite(p, HIGH);
  delay(1000);
  for (int p : pins) digitalWrite(p, LOW);
  delay(300);
  Serial.println("[TL] Self-test complete");

  connectWiFi();

  mqttClient.setServer(MQTT_BROKER, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setKeepAlive(15);
  mqttClient.setBufferSize(256);

  connectMQTT();

  // Start in ambulance-lane-green state
  transitionTo(STATE_AMB_GREEN);

  Serial.println("\n[NavPath] Traffic light ready. Awaiting commands...\n");
}

// ──────────────────────────────────────────────
//  Main Loop
// ──────────────────────────────────────────────

void loop() {
  // Maintain connections
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[WiFi] Lost connection — reconnecting...");
    connectWiFi();
  }
  if (!mqttClient.connected()) {
    connectMQTT();
  }

  mqttClient.loop();  // Process incoming MQTT messages

  // Run normal cycle only when not overridden
  if (!overrideActive) {
    updateNormalCycle();
  }

  // Blink status LED during override
  updateOverrideIndicator();
}
