#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

#include <vector>

#include "Shared.h"

// Destinations a rule can notify (bit mask)
enum : uint8_t { DEST_NTFY = 1, DEST_HA = 2, DEST_DISCORD = 4, DEST_WEBHOOK = 8, DEST_ALL = 15 };

// One alert rule. Stored in config.json as e.g.
//   {"id":1,"name":"Falling fast","type":"rate","dir":"fall","thr":2.0,"win":60,
//    "cool":60,"rep":0,"clr":75,"nclr":true,"pri":5,"to":["ntfy","ha"]}
// type "rate":  dir rise | fall | either, thr in mbar/hr over "win" minutes
// type "level": dir above | below, thr in mbar (sea-level pressure), "hyst" mbar to clear
// type "local": like "level" on local (station) pressure, as the sensor reads it
struct AlertRule {
  uint8_t id = 0;            // stable, 1..255
  bool enabled = true;
  String name;
  bool isLevel = false;      // false = rate rule, true = level rule
  uint8_t metric = 0;        // level rules: 0 sea-level pressure (mbar), 1 temperature (°C), 2 humidity (%),
                             // 3 local (station) pressure (mbar)
  uint16_t holdMin = 0;      // condition must last this long before the rule fires (0 = at once)
  int8_t dir = -1;           // rate: 1 rise, -1 fall, 0 either; level: 1 above, -1 below
  float threshold = 1.5f;    // mbar/hr (rate, positive), or the level in the metric's unit
  uint16_t windowMin = 60;   // rate rules
  uint16_t cooldownMin = 60; // min time between alerts from this rule
  uint16_t repeatMin = 0;    // remind while still active (0 = once per event)
  uint8_t clearPct = 75;     // rate: clears below threshold * clearPct%
  float hysteresis = 1.0f;   // level: clears this far back past the threshold (metric's unit)
  bool notifyClear = true;
  uint8_t priority = 4;      // ntfy priority 1..5
  uint8_t dests = DEST_ALL;
  bool led = true;           // show this rule's alert / approaching state on the status LED
};

static constexpr size_t MAX_RULES = 12;

struct AppConfig {
  // Device
  String deviceName = PRODUCT_NAME;
  String adminPass = "";                      // empty = no login required
  String tz = "EST5EDT,M3.2.0,M11.1.0";       // POSIX TZ string
  String ntpServer = "pool.ntp.org";          // primary; time.google.com and time.nist.gov are fallbacks
  float altitudeM = 0;                        // for sea-level pressure display
  bool altAuto = true;                        // set altitude from the Wi-Fi location's ground elevation
  bool geo = true;                            // look up location from nearby Wi-Fi (BeaconDB)
  bool updCheck = true;                       // check GitHub daily for newer firmware (installing is a button)
  float tempOffset = 0;                       // °C, corrects self-heating
  float humOffset = 0;                        // %RH
  float pressOffset = 0;                      // mbar, added to the sensor's pressure (matching units)
  String sensorType = "auto";                 // auto | bme280 | aht20_bmp280 | bmp280

  // Wi-Fi
  String wifiSsid;
  bool setupDone = false;  // settings saved from the home network once; ends the barobuddy.local name
  String wifiPass;
  String apPass = DEFAULT_AP_PASS;  // setup network (AP) password, 8-63 chars
  // Static IP on the home network (off = DHCP). Empty DNS = the gateway. Net falls back to DHCP until the
  // next restart if the values don't parse or name lookups fail with them.
  bool ipStatic = false;
  String ipAddr, ipGw, ipMask = "255.255.255.0", ipDns1, ipDns2;

  // Alerts
  uint16_t windowMin = 60;      // window for the rate shown on the dashboard / sent to HA
  std::vector<AlertRule> rules; // filled with defaults by ConfigStore::begin()

  // Status LED
  uint8_t ledMode = 2;          // 0 off, 1 device status only, 2 status + alerts
  uint8_t ledBright = 20;       // % of full brightness
  bool ledBeat = false;         // short dim blink every few seconds when all is normal
  uint8_t ledNear = 75;         // "approaching": rate at this % of a rule's threshold (0 = off)
  uint8_t ledQuietStart = 0;    // quiet hours, local time, start hour..end hour (equal = off)
  uint8_t ledQuietEnd = 0;
  bool ledQuietAlerts = true;   // still show active alerts during quiet hours
  int8_t ledPin = LED_PIN_DEFAULT;  // -1 = no LED
  bool ledRgb = LED_RGB_DEFAULT;    // true: WS2812 RGB, false: plain LED (PWM)

  // Storage
  uint16_t retentionDays = 60;
  uint8_t flushMin = 5;      // history RAM -> flash every N minutes (1-60); a power cut loses up to N
  bool tempF = false;        // show Fahrenheit first (both units are always shown)
  bool summaryOn = false;    // daily summary message (ntfy alert topic, Discord, webhook)
  uint8_t summaryHour = 8;   // local hour it's sent at

  // ntfy: off and without a topic until configured (no shared default topic: public topics are readable
  // by anyone who knows them, and messages carry the device's IP)
  bool ntfyEnabled = false;
  String ntfyTopic;
  String ntfyServer = "https://ntfy.sh";
  String ntfyToken;
  bool ntfySystem = true;       // device messages: startup / update, warm-up done, sensor lost / back
  String ntfySysTopic;          // system messages topic (e.g. a fleet topic); empty = same as alerts
  bool hideNet = true;          // keep the IP address / Wi-Fi details out of notifications

  // MQTT / Home Assistant
  bool mqttEnabled = false;
  String mqttHost;
  uint16_t mqttPort = 1883;
  String mqttUser;
  String mqttPass;
  String mqttPrefix = "homeassistant";
  String mqttBase;              // empty = barobuddy/<id>
  bool haCtl = true;            // allow settings, restart and firmware install from Home Assistant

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
const char* typeName(const AlertRule& r);  // rate | level | temp | hum
const char* dirName(const AlertRule& r);
// includeSecrets=false masks passwords/tokens and adds a "_has" object
void toJson(JsonDocument& doc, bool includeSecrets);
// Secrets: empty string keeps the stored value, "-" clears it (unless loading)
// wifiChanged: Wi-Fi or sensor type changed (needs a reboot)
void fromJson(JsonVariantConst obj, bool loading, bool& wifiChanged, bool& netChanged);
}  // namespace ConfigStore
