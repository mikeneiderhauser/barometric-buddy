#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

#include <vector>

// Destinations a rule can notify (bit mask)
enum : uint8_t { DEST_NTFY = 1, DEST_HA = 2, DEST_DISCORD = 4, DEST_WEBHOOK = 8, DEST_ALL = 15 };

// One alert rule. Stored in config.json as e.g.
//   {"id":1,"name":"Falling fast","type":"rate","dir":"fall","thr":2.0,"win":60,
//    "cool":60,"rep":0,"clr":75,"nclr":true,"pri":5,"to":["ntfy","ha"]}
// type "rate":  dir rise | fall | either, thr in mbar/hr over "win" minutes
// type "level": dir above | below, thr in mbar (sea-level pressure), "hyst" mbar to clear
struct AlertRule {
  uint8_t id = 0;            // stable, 1..255
  bool enabled = true;
  String name;
  bool isLevel = false;      // false = rate rule, true = level rule
  int8_t dir = -1;           // rate: 1 rise, -1 fall, 0 either; level: 1 above, -1 below
  float threshold = 1.5f;    // mbar/hr (rate) or mbar (level), always positive
  uint16_t windowMin = 60;   // rate rules
  uint16_t cooldownMin = 60; // min time between alerts from this rule
  uint16_t repeatMin = 0;    // remind while still active (0 = once per event)
  uint8_t clearPct = 75;     // rate: clears below threshold * clearPct%
  float hysteresis = 1.0f;   // level: clears this many mbar back past the threshold
  bool notifyClear = true;
  uint8_t priority = 4;      // ntfy priority 1..5
  uint8_t dests = DEST_ALL;
};

static constexpr size_t MAX_RULES = 12;

struct AppConfig {
  // Device
  String deviceName = "Pressure Monitor";
  String adminPass = "";                      // empty = no login required
  String tz = "EST5EDT,M3.2.0,M11.1.0";       // POSIX TZ string
  float altitudeM = 0;                        // for sea-level pressure display
  float tempOffset = 0;                       // °C, corrects self-heating
  float humOffset = 0;                        // %RH
  String sensorType = "auto";                 // auto | bme280 | aht20_bmp280 | bmp280

  // Wi-Fi
  String wifiSsid;
  String wifiPass;

  // Alerts
  uint16_t windowMin = 60;      // window for the rate shown on the dashboard / sent to HA
  std::vector<AlertRule> rules; // filled with defaults by ConfigStore::begin()

  // Storage
  uint16_t retentionDays = 60;

  // ntfy (DEFAULT_NTFY_TOPIC in platformio.ini pre-fills every new unit)
#ifdef DEFAULT_NTFY_TOPIC
  bool ntfyEnabled = true;
  String ntfyTopic = DEFAULT_NTFY_TOPIC;
#else
  bool ntfyEnabled = false;
  String ntfyTopic;
#endif
  String ntfyServer = "https://ntfy.sh";
  String ntfyToken;

  // MQTT / Home Assistant
  bool mqttEnabled = false;
  String mqttHost;
  uint16_t mqttPort = 1883;
  String mqttUser;
  String mqttPass;
  String mqttPrefix = "homeassistant";
  String mqttBase;              // empty = pressuremon/<id>

  // Discord webhook
  bool discordEnabled = false;
  String discordUrl;

  // Generic JSON webhook
  bool webhookEnabled = false;
  String webhookUrl;
};

extern AppConfig cfg;
extern String deviceId;   // last 3 bytes of MAC, hex

namespace ConfigStore {
void begin();
bool load();
bool save();
void factoryReset();
std::vector<AlertRule> defaultRules();
void ruleToJson(const AlertRule& r, JsonObject o);
const char* dirName(const AlertRule& r);
// includeSecrets=false masks passwords/tokens and adds a "_has" object
void toJson(JsonDocument& doc, bool includeSecrets);
// Secrets: empty string keeps the stored value, "-" clears it (unless loading)
// wifiChanged: Wi-Fi or sensor type changed (needs a reboot)
void fromJson(JsonVariantConst obj, bool loading, bool& wifiChanged, bool& netChanged);
}  // namespace ConfigStore
