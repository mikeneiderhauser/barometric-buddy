#include "MqttHA.h"

#include <ArduinoJson.h>
#include <PubSubClient.h>
#include <Update.h>
#include <WiFi.h>

#include "AlertEngine.h"
#include "Config.h"
#include "FwUpdate.h"
#include "Net.h"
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
String lastUpdateState;          // last firmware state sent (re-sent only when it changes)
uint32_t lastUpdateCheckMs = 0;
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

void publishJson(const String& topic, JsonDocument& d, bool retain) {
  String payload;
  serializeJson(d, payload);
  if (!mqtt.publish(topic.c_str(), payload.c_str(), retain)) {
    Serial.printf("[mqtt] publish failed (%u bytes) to %s\n", (unsigned)payload.length(),
                  topic.c_str());
  }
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
    mqtt.publish((prefix + "/" + e.comp + "/" OLD_MQTT_PREFIX "_" + deviceId + "/" + e.key + "/config").c_str(), "",
                 true);
  }

  // Remove entities used by earlier firmware
  mqtt.publish((prefix + "/sensor/" OLD_MQTT_PREFIX "_" + deviceId + "/alert_state/config").c_str(), "", true);
  mqtt.publish((prefix + "/event/" OLD_MQTT_PREFIX "_" + deviceId + "/alert_event/config").c_str(), "", true);
  if (base == String(MQTT_PREFIX "/") + deviceId) {  // default base: clear the old retained state/status
    String old = String(OLD_MQTT_PREFIX "/") + deviceId;
    mqtt.publish((old + "/state").c_str(), "", true);
    mqtt.publish((old + "/status").c_str(), "", true);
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
    u["command_topic"] = base + "/cmd";
    u["payload_install"] = "install";
    u["availability_topic"] = avail;
    addDevice(u);
    publishJson(prefix + "/update/" MQTT_PREFIX "_" + deviceId + "/firmware/config", u, true);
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
}

void onMessage(char* topic, byte* payload, unsigned int len) {
  // HA restarted: re-announce so entities come back immediately
  if (String(topic) == prefix + "/status" && len == 6 && memcmp(payload, "online", 6) == 0) {
    discoveryPending = true;
  }
  // Install from HA's update entity: the same as the web UI's button (official GitHub release only)
  if (String(topic) == base + "/cmd" && len == 7 && memcmp(payload, "install", 7) == 0) {
    installRequested = true;
  }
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
    discoveryPending = true;
    lastUpdateState = "";
    setStatus("connected to " + host);
    Serial.println("[mqtt] connected");
  }
  isConnected = true;
  mqtt.loop();

  if (discoveryPending) {
    discoveryPending = false;
    publishDiscovery();
    discoveryAtMs = millis();
    statePending = true;
  }

  if (installRequested) {
    installRequested = false;
    String err;
    if (Update.isRunning()) err = "a firmware upload is in progress";
    if (err.isEmpty() && FwUpdate::requestInstall(err)) Serial.println("[mqtt] firmware install requested from Home Assistant");
    else Serial.printf("[mqtt] install from Home Assistant refused: %s\n", err.c_str());
    lastUpdateState = "";  // re-send at once (in_progress, or back to idle)
  }
  if (millis() - lastUpdateCheckMs > 5000 || lastUpdateState.isEmpty()) {
    lastUpdateCheckMs = millis();
    String u = updateState();
    if (u != lastUpdateState && mqtt.publish((base + "/update").c_str(), u.c_str(), true)) lastUpdateState = u;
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
    d["rule_type"] = !ev.isLevel ? "rate" : (ev.metric == 1 ? "temp" : (ev.metric == 2 ? "hum" : "level"));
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
