#include "MqttHA.h"

#include <ArduinoJson.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <Update.h>
#include <WiFi.h>

#include <utility>
#include <vector>

#include "AlertEngine.h"
#include "Config.h"
#include "FwUpdate.h"
#include "Net.h"
#include "Notify.h"
#include "Shared.h"

namespace {
WiFiClient net;
PubSubClient mqtt(net);
QueueHandle_t evq = nullptr;

bool enabled = false;
volatile bool needReconfig = true;
volatile bool isConnected = false;
bool discoveryPending = false;
bool statePending = false;
bool installRequested = false;  // HA's update entity pressed Install (handled in loop)
String lastCheckStatus;          // last update check result sent (<base>/update_check)
String lastUpdateState;          // last firmware state sent (re-sent only when it changes)
uint32_t lastUpdateCheckMs = 0;
bool allowCtl = true;            // cfg.haCtl: settings, restart and install from Home Assistant
bool restartRequested = false;
bool checkRequested = false;  // HA's "Check for updates" button
std::vector<std::pair<String, String>> pendingSet;  // settings from HA, applied in loop (not in the callback)
String lastSettings, lastRuleSig;  // last settings state sent; rule ids/names/types (a change re-announces)
uint32_t lastSettingsCheckMs = 0;
uint32_t discoveryAtMs = 0;  // events wait a few seconds after discovery so HA has the event entity
uint32_t lastAttempt = 0;
uint32_t retryMs = 15000;  // reconnect backoff: 15 s doubling to 5 min (connect blocks the loop)

String host, user, pass, prefix, base, devName;
uint16_t port = 1883;
String lastStatus = "disabled";
SemaphoreHandle_t statusMutex = nullptr;

void setStatus(const String& s) {
  Lock l(statusMutex);
  lastStatus = s;
}

String uid(const char* key) { return MQTT_PREFIX "_" + deviceId + "_" + key; }

void addDevice(JsonDocument& d) {
  JsonObject dev = d["device"].to<JsonObject>();
  JsonArray ids = dev["identifiers"].to<JsonArray>();
  ids.add(MQTT_PREFIX "_" + deviceId);
  dev["name"] = devName;
  dev["manufacturer"] = "DIY";
  dev["model"] = BOARD_MODEL " " PRODUCT_NAME;
  dev["sw_version"] = FW_VERSION;
  dev["configuration_url"] = "http://" + WiFi.localIP().toString() + "/";
  // Lets HA match the device by MAC (shown on the device page, links it to router integrations)
  JsonArray conn = dev["connections"].to<JsonArray>().add<JsonArray>();
  conn.add("mac");
  conn.add(WiFi.macAddress());
}

// A publish blocks while the socket won't take data: NetworkClient::write waits up to 10 s per message
// (10 x 1 s select). Discovery sends ~40 messages, so a stalled broker or link once kept the main loop
// past its 30 s watchdog (core dump: loopTask in NetworkClient::write from publishDiscovery). So after one
// failure the rest of the batch is skipped and loop() drops the connection (reconnect re-announces);
// each message that went out feeds the loop watchdog.
bool pubFailed = false;

bool pub(const char* topic, const char* payload, bool retain) {
  if (pubFailed || !mqtt.connected()) return false;
  if (!mqtt.publish(topic, payload, retain)) {
    Serial.printf("[mqtt] publish failed (%u bytes) to %s\n", (unsigned)strlen(payload), topic);
    pubFailed = true;
    return false;
  }
  feedLoopWDT();
  return true;
}

void publishJson(const String& topic, JsonDocument& d, bool retain) {
  String payload;
  serializeJson(d, payload);
  pub(topic.c_str(), payload.c_str(), retain);
}

// ---- Settings from Home Assistant (cfg.haCtl) ----
// Entities with entity_category "config": altitude, altitude from location, pressure offset, restart, and per alert rule
// on/off, threshold, priority and (rate rules) window. State: retained JSON on <base>/settings; commands on
// <base>/set/<what> (alt, altAuto, pOff, rule/<id>/on|thr|pri|win), applied through ConfigStore::fromJson like
// the web UI's settings, so the same limits apply.

String cfgTopic(const char* comp, const String& key) {
  return prefix + "/" + comp + "/" MQTT_PREFIX "_" + deviceId + "/" + key + "/config";
}
void clearEntity(const char* comp, const String& key) { pub(cfgTopic(comp, key).c_str(), "", true); }

void ctlEntity(JsonDocument& d, const String& key, const String& name, const String& cmd) {
  d["name"] = name;
  d["unique_id"] = uid(key.c_str());
  d["has_entity_name"] = true;
  d["entity_category"] = "config";
  d["availability_topic"] = base + "/status";
  d["state_topic"] = base + "/settings";
  d["command_topic"] = base + "/set/" + cmd;
  addDevice(d);
}

struct RuleInfo {
  uint8_t id;
  String name;
  bool level;
  uint8_t metric;
};

std::vector<RuleInfo> ruleInfos() {
  std::vector<RuleInfo> v;
  Lock l(cfgMutex);
  for (const AlertRule& r : cfg.rules) v.push_back({r.id, r.name, r.isLevel, r.metric});
  return v;
}

// Rule ids with entities in HA, kept in NVS so a rule deleted while offline still loses its entities
void loadAnnounced(uint8_t* m) {
  memset(m, 0, 32);
  Preferences p;
  if (!p.begin("pm", true)) return;
  if (p.isKey("haRules")) p.getBytes("haRules", m, 32);
  p.end();
}
void saveAnnounced(const uint8_t* m) {
  Preferences p;
  if (!p.begin("pm", false)) return;
  p.putBytes("haRules", m, 32);
  p.end();
}

void announceRule(const RuleInfo& r) {
  String k = "rule" + String(r.id), cmd = "rule/" + String(r.id) + "/", v = "value_json.r" + String(r.id);
  {
    JsonDocument d;
    ctlEntity(d, k + "_on", r.name, cmd + "on");
    d["value_template"] = "{{ 'ON' if " + v + ".on else 'OFF' }}";
    d["icon"] = "mdi:bell-cog-outline";
    publishJson(cfgTopic("switch", k + "_on"), d, true);
  }
  {
    JsonDocument d;
    ctlEntity(d, k + "_thr", r.name + " threshold", cmd + "thr");
    d["value_template"] = "{{ " + v + ".thr }}";
    d["mode"] = "box";
    d["icon"] = "mdi:tune-vertical";
    if (!r.level) {
      d["unit_of_measurement"] = "mbar/h", d["min"] = 0.1, d["max"] = 20, d["step"] = 0.1;
    } else if (r.metric == 1) {
      d["unit_of_measurement"] = "\xC2\xB0" "C", d["min"] = -40, d["max"] = 85, d["step"] = 0.5;
    } else if (r.metric == 2) {
      d["unit_of_measurement"] = "%", d["min"] = 0, d["max"] = 100, d["step"] = 1;
    } else if (r.metric == 3) {
      d["unit_of_measurement"] = "mbar", d["min"] = 300, d["max"] = 1100, d["step"] = 0.5;
    } else {
      d["unit_of_measurement"] = "mbar", d["min"] = 800, d["max"] = 1100, d["step"] = 0.5;
    }
    publishJson(cfgTopic("number", k + "_thr"), d, true);
  }
  {
    JsonDocument d;
    ctlEntity(d, k + "_pri", r.name + " priority", cmd + "pri");
    d["value_template"] = "{{ " + v + ".pri }}";
    d["min"] = 1, d["max"] = 5, d["step"] = 1, d["mode"] = "slider";
    d["icon"] = "mdi:volume-high";
    publishJson(cfgTopic("number", k + "_pri"), d, true);
  }
  if (!r.level) {
    JsonDocument d;
    ctlEntity(d, k + "_win", r.name + " window", cmd + "win");
    d["value_template"] = "{{ " + v + ".win }}";
    d["unit_of_measurement"] = "min", d["min"] = 10, d["max"] = 360, d["step"] = 5, d["mode"] = "box";
    d["icon"] = "mdi:timer-outline";
    publishJson(cfgTopic("number", k + "_win"), d, true);
  } else {
    clearEntity("number", k + "_win");
  }
}

void clearRule(int id) {
  String k = "rule" + String(id);
  clearEntity("switch", k + "_on");
  clearEntity("number", k + "_thr");
  clearEntity("number", k + "_pri");
  clearEntity("number", k + "_win");
}

void publishSettingsDiscovery() {
  uint8_t was[32], now[32];
  loadAnnounced(was);
  memset(now, 0, sizeof(now));
  if (allowCtl) {
    {
      JsonDocument d;
      ctlEntity(d, "altitude", "Altitude", "alt");
      d["value_template"] = "{{ value_json.alt }}";
      d["unit_of_measurement"] = "m", d["min"] = -500, d["max"] = 9000, d["step"] = 1, d["mode"] = "box";
      d["icon"] = "mdi:image-filter-hdr";
      publishJson(cfgTopic("number", "altitude"), d, true);
    }
    {
      JsonDocument d;
      ctlEntity(d, "alt_auto", "Altitude from location", "altAuto");
      d["value_template"] = "{{ 'ON' if value_json.altAuto else 'OFF' }}";
      d["icon"] = "mdi:map-marker-radius";
      publishJson(cfgTopic("switch", "alt_auto"), d, true);
    }
    {
      JsonDocument d;
      ctlEntity(d, "press_offset", "Pressure offset", "pOff");
      d["value_template"] = "{{ value_json.pOff }}";
      d["unit_of_measurement"] = "mbar", d["min"] = -50, d["max"] = 50, d["step"] = 0.1, d["mode"] = "box";
      d["icon"] = "mdi:tune-variant";
      publishJson(cfgTopic("number", "press_offset"), d, true);
    }
    {
      JsonDocument d;
      d["name"] = "Restart";
      d["unique_id"] = uid("restart");
      d["has_entity_name"] = true;
      d["device_class"] = "restart";
      d["entity_category"] = "config";
      d["availability_topic"] = base + "/status";
      d["command_topic"] = base + "/cmd";
      d["payload_press"] = "restart";
      addDevice(d);
      publishJson(cfgTopic("button", "restart"), d, true);
    }
    {
      JsonDocument d;
      d["name"] = "Check for updates";
      d["unique_id"] = uid("check_update");
      d["has_entity_name"] = true;
      d["entity_category"] = "config";
      d["icon"] = "mdi:cloud-search-outline";
      d["availability_topic"] = base + "/status";
      d["command_topic"] = base + "/cmd";
      d["payload_press"] = "check";
      addDevice(d);
      publishJson(cfgTopic("button", "check_update"), d, true);
    }
    for (const RuleInfo& r : ruleInfos()) {
      announceRule(r);
      now[r.id / 8] |= 1 << (r.id % 8);
    }
  } else {
    clearEntity("number", "altitude");
    clearEntity("switch", "alt_auto");
    clearEntity("number", "press_offset");
    clearEntity("button", "restart");
    clearEntity("button", "check_update");
  }
  for (int id = 1; id < 256; id++)
    if ((was[id / 8] & (1 << (id % 8))) && !(now[id / 8] & (1 << (id % 8)))) clearRule(id);
  if (memcmp(was, now, sizeof(now))) saveAnnounced(now);
}

// Settings state, and a signature of the rules' ids, names and types (a change needs new entities)
String settingsState(String& sig) {
  JsonDocument d;
  sig = "";
  {
    Lock l(cfgMutex);
    d["alt"] = (int)lroundf(cfg.altitudeM);
    d["altAuto"] = cfg.altAuto;
    d["pOff"] = serialized(String(cfg.pressOffset, 1));
    for (const AlertRule& r : cfg.rules) {
      JsonObject o = d["r" + String(r.id)].to<JsonObject>();
      o["on"] = r.enabled;
      o["thr"] = serialized(String(r.threshold, 2));
      o["pri"] = r.priority;
      o["win"] = r.windowMin;
      sig += String(r.id) + ":" + r.name + ":" + (r.isLevel ? String(r.metric) : String("rate")) + ";";
    }
  }
  String out;
  serializeJson(d, out);
  return out;
}

void applySetting(const String& what, const String& val) {
  JsonDocument in;
  if (what == "alt") {
    in["alt"] = val.toFloat();
    in["altAuto"] = false;  // a typed altitude stays (the location lookup would overwrite it)
  } else if (what == "altAuto") {
    in["altAuto"] = val == "ON";
  } else if (what == "pOff") {
    in["pOff"] = val.toFloat();
  } else if (what.startsWith("rule/")) {
    int s = what.indexOf('/', 5);
    if (s < 0) return;
    int id = what.substring(5, s).toInt();
    String f = what.substring(s + 1);
    if (f != "on" && f != "thr" && f != "pri" && f != "win") return;
    std::vector<AlertRule> rules;
    {
      Lock l(cfgMutex);
      rules = cfg.rules;
    }
    JsonArray arr = in["rules"].to<JsonArray>();
    bool found = false;
    for (const AlertRule& r : rules) {
      JsonObject o = arr.add<JsonObject>();
      ConfigStore::ruleToJson(r, o);
      if (r.id != id) continue;
      found = true;
      if (f == "on") o["en"] = val == "ON";
      else if (f == "thr") o["thr"] = val.toFloat();
      else if (f == "pri") o["pri"] = val.toInt();
      else o["win"] = val.toInt();
    }
    if (!found) return;
  } else {
    return;
  }
  bool wifiChanged = false, netChanged = false;
  ConfigStore::fromJson(in.as<JsonVariantConst>(), false, wifiChanged, netChanged);
  bool ok = ConfigStore::save();
  Serial.printf("[mqtt] from Home Assistant: %s = %s (%s)\n", what.c_str(), val.c_str(), ok ? "saved" : "SAVE FAILED");
  lastSettings = "";  // send the new values at once
}

void publishDiscovery() {
  struct Ent {
    const char* comp;
    const char* key;
    const char* name;
    const char* devClass;
    const char* unit;
    const char* tmpl;
    const char* icon;
    bool diag;  // entity_category diagnostic (shown under Diagnostic on the device page)
  };
  static const Ent ents[] = {
      // No "pressure" device class on purpose: with it, HA converts to the unit system's unit (inHg in
      // US installs) and MQTT discovery can't suggest another. Without it HA shows mbar, as sent.
      {"sensor", "pressure", "Pressure", nullptr, "mbar", "{{ value_json.pressure }}", "mdi:gauge", false},
      {"sensor", "sea_level_pressure", "Sea-level pressure", nullptr, "mbar",
       "{{ value_json.sea_level }}", "mdi:gauge", false},
      {"sensor", "temperature", "Temperature", "temperature", "\xC2\xB0" "C",
       "{{ value_json.temperature }}", nullptr, false},
      {"sensor", "humidity", "Humidity", "humidity", "%", "{{ value_json.humidity }}", nullptr, false},
      {"sensor", "pressure_rate", "Pressure rate", nullptr, "mbar/h", "{{ value_json.rate }}",
       "mdi:chart-line-variant", false},
      {"sensor", "active_alerts", "Active alerts", nullptr, nullptr, "{{ value_json.active }}",
       "mdi:alert-outline", false},
      {"binary_sensor", "any_alert", "Alert", nullptr, nullptr,
       "{{ 'ON' if value_json.active != 'none' else 'OFF' }}", "mdi:bell-alert", false},
      {"binary_sensor", "rising_alert", "Rising alert", nullptr, nullptr,
       "{{ 'ON' if value_json.rising else 'OFF' }}", "mdi:trending-up", false},
      {"binary_sensor", "falling_alert", "Falling alert", nullptr, nullptr,
       "{{ 'ON' if value_json.falling else 'OFF' }}", "mdi:trending-down", false},
      {"sensor", "ip_address", "IP address", nullptr, nullptr, "{{ value_json.ip }}", "mdi:ip-network", true},
      {"sensor", "mac_address", "MAC address", nullptr, nullptr, "{{ value_json.mac }}", "mdi:network-outline",
       true},
      {"sensor", "wifi_signal", "Wi-Fi signal", "signal_strength", "dBm", "{{ value_json.rssi }}", nullptr, true},
  };

  const String avail = base + "/status";
  const String stateTopic = base + "/state";

  for (const Ent& e : ents) {
    JsonDocument d;
    d["name"] = e.name;
    d["unique_id"] = uid(e.key);
    d["has_entity_name"] = true;
    d["state_topic"] = stateTopic;
    d["value_template"] = e.tmpl;
    d["availability_topic"] = avail;
    if (e.devClass) d["device_class"] = e.devClass;
    if (e.unit) {
      d["unit_of_measurement"] = e.unit;
      d["state_class"] = "measurement";
    }
    if (e.icon) d["icon"] = e.icon;
    if (e.diag) d["entity_category"] = "diagnostic";
    if (strcmp(e.key, "pressure_rate") == 0) d["suggested_display_precision"] = 2;
    if (strcmp(e.unit ? e.unit : "", "mbar") == 0) d["suggested_display_precision"] = 1;
    addDevice(d);
    publishJson(prefix + "/" + e.comp + "/" MQTT_PREFIX "_" + deviceId + "/" + e.key + "/config", d,
                true);
    // Remove the same entity announced under the name used before the rename
    pub((prefix + "/" + e.comp + "/" OLD_MQTT_PREFIX "_" + deviceId + "/" + e.key + "/config").c_str(), "",
                 true);
  }

  // Remove entities used by earlier firmware
  pub((prefix + "/sensor/" OLD_MQTT_PREFIX "_" + deviceId + "/alert_state/config").c_str(), "", true);
  pub((prefix + "/event/" OLD_MQTT_PREFIX "_" + deviceId + "/alert_event/config").c_str(), "", true);
  if (base == String(MQTT_PREFIX "/") + deviceId) {  // default base: clear the old retained state/status
    String old = String(OLD_MQTT_PREFIX "/") + deviceId;
    pub((old + "/state").c_str(), "", true);
    pub((old + "/status").c_str(), "", true);
  }

  // Update entity: installed / latest firmware (from the daily update check), Install button in HA
  {
    JsonDocument u;
    u["name"] = "Firmware";
    u["unique_id"] = uid("firmware");
    u["has_entity_name"] = true;
    u["device_class"] = "firmware";
    u["entity_category"] = "config";
    u["state_topic"] = base + "/update";
    if (allowCtl) {
      u["command_topic"] = base + "/cmd";
      u["payload_install"] = "install";
    }
    u["availability_topic"] = avail;
    addDevice(u);
    publishJson(prefix + "/update/" MQTT_PREFIX "_" + deviceId + "/firmware/config", u, true);
  }
  // The update check's last result, e.g. why GitHub couldn't be reached (DNS, TLS error, memory)
  {
    JsonDocument u;
    u["name"] = "Update check";
    u["unique_id"] = uid("update_check");
    u["has_entity_name"] = true;
    u["entity_category"] = "diagnostic";
    u["icon"] = "mdi:cloud-check-outline";
    u["state_topic"] = base + "/update_check";
    // explicit: HA keeps an entity's old value_template when a newer config just leaves it out (0.1.8 had one)
    u["value_template"] = "{{ value }}";
    u["availability_topic"] = avail;
    addDevice(u);
    publishJson(cfgTopic("sensor", "update_check"), u, true);
  }

  // Event entity: fires on every alert, easy to use as an automation trigger
  JsonDocument d;
  d["name"] = "Pressure alert";
  d["unique_id"] = uid("alert_event");
  d["has_entity_name"] = true;
  d["state_topic"] = base + "/event";
  d["availability_topic"] = avail;
  d["icon"] = "mdi:bell-alert";
  JsonArray types = d["event_types"].to<JsonArray>();
  types.add("rising");
  types.add("falling");
  types.add("above");
  types.add("below");
  types.add("cleared");
  types.add("test");
  types.add("system");  // device messages: started / updated, warm-up done, sensor lost / back
  addDevice(d);
  publishJson(prefix + "/event/" MQTT_PREFIX "_" + deviceId + "/alert_event/config", d, true);
  publishSettingsDiscovery();
  Serial.println("[mqtt] discovery published");
}

void loadCfg() {
  Lock l(cfgMutex);
  enabled = cfg.mqttEnabled && cfg.mqttHost.length();
  host = cfg.mqttHost;
  port = cfg.mqttPort;
  user = cfg.mqttUser;
  pass = cfg.mqttPass;
  prefix = cfg.mqttPrefix;
  base = cfg.mqttBase.length() ? cfg.mqttBase : String(MQTT_PREFIX "/") + deviceId;
  devName = cfg.deviceName;
  allowCtl = cfg.haCtl;
}

void onMessage(char* topic, byte* payload, unsigned int len) {
  // HA restarted: re-announce so entities come back immediately
  if (String(topic) == prefix + "/status" && len == 6 && memcmp(payload, "online", 6) == 0) {
    discoveryPending = true;
  }
  if (!allowCtl) return;
  String t(topic);
  // Install from HA's update entity: the same as the web UI's button (official GitHub release only)
  if (t == base + "/cmd" && len == 7 && memcmp(payload, "install", 7) == 0) installRequested = true;
  if (t == base + "/cmd" && len == 7 && memcmp(payload, "restart", 7) == 0) restartRequested = true;
  if (t == base + "/cmd" && len == 5 && memcmp(payload, "check", 5) == 0) checkRequested = true;
  // Settings: copied here, applied in loop (publishing from the callback would reuse its buffer)
  String setp = base + "/set/";
  if (t.startsWith(setp) && len > 0 && len < 24 && pendingSet.size() < 8)
    pendingSet.emplace_back(t.substring(setp.length()), String((const char*)payload, len));
}

// State for the update entity. latest = installed when there's nothing newer (or the check is off).
String updateState() {
  JsonDocument s;
  JsonObject o = s.to<JsonObject>();
  FwUpdate::statusJson(o);
  String latest = FW_VERSION;
  if (o["newer"] | false) {
    latest = o["latest"] | FW_VERSION;
    if (latest.startsWith("v")) latest = latest.substring(1);
  }
  JsonDocument d;
  d["installed_version"] = FW_VERSION;
  d["latest_version"] = latest;
  d["title"] = PRODUCT_NAME;
  if (o["url"].is<const char*>()) d["release_url"] = o["url"];
  d["in_progress"] = FwUpdate::installing();
  String out;
  serializeJson(d, out);
  return out;
}
}  // namespace

namespace MqttHA {

void begin() {
  statusMutex = xSemaphoreCreateMutex();
  evq = xQueueCreate(8, sizeof(AlertEvent));
  mqtt.setBufferSize(1536);
  mqtt.setKeepAlive(30);
  mqtt.setSocketTimeout(5);
  mqtt.setCallback(onMessage);
}

void reconfigure() { needReconfig = true; }

bool connected() { return isConnected; }

String status() {
  Lock l(statusMutex);
  return lastStatus;
}

void queueEvent(const AlertEvent& ev) {
  if (evq && (ev.dests & DEST_HA)) xQueueSend(evq, &ev, 0);
}

void publishState() { statePending = true; }

void loop() {
  if (needReconfig) {
    needReconfig = false;
    if (mqtt.connected()) {
      mqtt.publish((base + "/status").c_str(), "offline", true);
      mqtt.disconnect();
    }
    loadCfg();
    if (enabled) mqtt.setServer(host.c_str(), port);  // host String stays alive (static)
    lastAttempt = 0;
    retryMs = 15000;
    setStatus(enabled ? "connecting" : "disabled");
  }

  if (!enabled) {
    isConnected = false;
    AlertEvent drop;
    while (xQueueReceive(evq, &drop, 0) == pdTRUE) {}
    return;
  }
  if (!Net::ready()) {
    isConnected = false;
    return;
  }

  if (!mqtt.connected()) {
    isConnected = false;
    if (lastAttempt && millis() - lastAttempt < retryMs) return;
    lastAttempt = millis();
    String cid = MQTT_PREFIX "-" + deviceId;
    String will = base + "/status";
    bool ok = mqtt.connect(cid.c_str(), user.length() ? user.c_str() : nullptr,
                           user.length() ? pass.c_str() : nullptr, will.c_str(), 0, true,
                           "offline");
    if (!ok) {
      retryMs = retryMs * 2 > 300000 ? 300000 : retryMs * 2;
      setStatus("connect failed (rc=" + String(mqtt.state()) + "), retry in " + String(retryMs / 1000) + " s");
      return;
    }
    retryMs = 15000;
    mqtt.publish(will.c_str(), "online", true);
    mqtt.subscribe((prefix + "/status").c_str());
    mqtt.subscribe((base + "/cmd").c_str());
    mqtt.subscribe((base + "/set/#").c_str());
    discoveryPending = true;
    lastUpdateState = "";
    lastSettings = "";
    lastRuleSig = "";
    setStatus("connected to " + host);
    Serial.println("[mqtt] connected");
  }
  isConnected = true;
  mqtt.loop();

  if (discoveryPending) {
    discoveryPending = false;
    pubFailed = false;
    publishDiscovery();
    discoveryAtMs = millis();
    if (pubFailed) {  // the broker or link stalled: start over on a fresh connection
      pubFailed = false;
      Serial.println("[mqtt] discovery interrupted, reconnecting");
      mqtt.disconnect();
      isConnected = false;
      setStatus("send stalled, reconnecting");
      return;
    }
    statePending = true;
  }

  while (!pendingSet.empty()) {
    std::pair<String, String> c = pendingSet.front();
    pendingSet.erase(pendingSet.begin());
    applySetting(c.first, c.second);
  }
  if (checkRequested) {
    checkRequested = false;
    Serial.println("[mqtt] update check requested from Home Assistant");
    FwUpdate::requestCheck();
    lastUpdateState = "";
  }
  if (restartRequested) {
    restartRequested = false;
    Serial.println("[mqtt] restart requested from Home Assistant");
    g_requestReboot = true;
  }
  if (millis() - lastSettingsCheckMs > 5000 || lastSettings.isEmpty()) {
    lastSettingsCheckMs = millis();
    String sig, st = settingsState(sig);
    if (sig != lastRuleSig) {
      if (!lastRuleSig.isEmpty()) discoveryPending = true;  // rules added, removed or renamed: re-announce
      lastRuleSig = sig;
    }
    if (st != lastSettings && mqtt.publish((base + "/settings").c_str(), st.c_str(), true)) lastSettings = st;
  }

  if (installRequested) {
    installRequested = false;
    String err;
    if (Update.isRunning()) err = "a firmware upload is in progress";
    if (err.isEmpty() && FwUpdate::requestInstall(err)) Serial.println("[mqtt] firmware install requested from Home Assistant");
    else {
      Serial.printf("[mqtt] install from Home Assistant refused: %s\n", err.c_str());
      Notify::system("Update not started", "Install from Home Assistant refused: " + err + ".", 3, "warning");
    }
    lastUpdateState = "";  // re-send at once (in_progress, or back to idle)
  }
  if (millis() - lastUpdateCheckMs > 5000 || lastUpdateState.isEmpty()) {
    lastUpdateCheckMs = millis();
    String u = updateState();
    if (u != lastUpdateState && mqtt.publish((base + "/update").c_str(), u.c_str(), true)) {
      if (lastUpdateState.isEmpty()) lastCheckStatus = "";  // (re)connected: send the check's result too
      lastUpdateState = u;
    }
    // the check's result on a topic of its own: HA's update entity rejects any key it doesn't know
    JsonDocument s;
    JsonObject o = s.to<JsonObject>();
    FwUpdate::statusJson(o);
    String st = o["status"] | "";
    if (st.length() > 250) st = st.substring(0, 250);  // HA sensor states are capped at 255 characters
    if (st != lastCheckStatus && mqtt.publish((base + "/update_check").c_str(), st.c_str(), true)) lastCheckStatus = st;
  }

  if (statePending) {
    statePending = false;
    JsonDocument d;
    auto put = [&](const char* k, float v, int dec) {
      if (isnan(v)) d[k] = nullptr;
      else d[k] = serialized(String(v, dec));
    };
    put("pressure", live.pressure, 2);
    put("sea_level", live.seaLevel, 2);
    put("temperature", live.tempC, 1);
    put("humidity", live.humidity, 1);
    if (live.rateValid) put("rate", live.rate, 3);
    else d["rate"] = nullptr;
    d["active"] = AlertEngine::activeNames();
    d["rising"] = AlertEngine::rising();
    d["falling"] = AlertEngine::falling();
    d["ip"] = WiFi.localIP().toString();
    d["mac"] = WiFi.macAddress();
    d["rssi"] = WiFi.RSSI();
    publishJson(base + "/state", d, true);
  }

  AlertEvent ev;
  // Right after (re)connecting, give HA time to create the entities: the startup message is queued
  // before MQTT connects and would otherwise be published before the event entity exists.
  if (discoveryAtMs && millis() - discoveryAtMs < 5000) return;
  while (xQueueReceive(evq, &ev, 0) == pdTRUE) {
    JsonDocument d;
    d["event_type"] = Notify::eventType(ev);
    d["rule"] = ev.rule;
    d["rule_type"] = !ev.isLevel ? "rate" : (ev.metric == 1 ? "temp" : (ev.metric == 2 ? "hum" : (ev.metric == 3 ? "local" : "level")));
    d["priority"] = ev.priority;  // ntfy-style 1..5; the HA blueprint uses it for critical alerts
    d["reminder"] = ev.kind == AlertKind::Reminder;
    d["simulated"] = ev.simulated;
    d["value"] = ev.value;
    d["threshold"] = ev.threshold;
    d["pressure"] = ev.pressure;
    if (!isnan(ev.tempC)) d["temperature"] = ev.tempC;
    if (!isnan(ev.humidity)) d["humidity"] = ev.humidity;
    d["window_min"] = ev.windowMin;
    d["title"] = Notify::title(ev, devName);
    d["message"] = Notify::message(ev);
    publishJson(base + "/event", d, false);
  }
}

}  // namespace MqttHA
