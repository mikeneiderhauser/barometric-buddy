#include "MqttHA.h"

#include <ArduinoJson.h>
#include <PubSubClient.h>
#include <WiFi.h>

#include "AlertEngine.h"
#include "Config.h"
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
uint32_t lastAttempt = 0;

String host, user, pass, prefix, base, devName;
uint16_t port = 1883;
String lastStatus = "disabled";
SemaphoreHandle_t statusMutex = nullptr;

void setStatus(const String& s) {
  Lock l(statusMutex);
  lastStatus = s;
}

String uid(const char* key) { return "pressuremon_" + deviceId + "_" + key; }

void addDevice(JsonDocument& d) {
  JsonObject dev = d["device"].to<JsonObject>();
  JsonArray ids = dev["identifiers"].to<JsonArray>();
  ids.add("pressuremon_" + deviceId);
  dev["name"] = devName;
  dev["manufacturer"] = "DIY";
  dev["model"] = BOARD_MODEL " Pressure Monitor";
  dev["sw_version"] = FW_VERSION;
  dev["configuration_url"] = "http://" + WiFi.localIP().toString() + "/";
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
  };
  static const Ent ents[] = {
      {"sensor", "pressure", "Pressure", "pressure", "mbar", "{{ value_json.pressure }}", nullptr},
      {"sensor", "sea_level_pressure", "Sea-level pressure", "pressure", "mbar",
       "{{ value_json.sea_level }}", nullptr},
      {"sensor", "temperature", "Temperature", "temperature", "\xC2\xB0" "C",
       "{{ value_json.temperature }}", nullptr},
      {"sensor", "humidity", "Humidity", "humidity", "%", "{{ value_json.humidity }}", nullptr},
      {"sensor", "pressure_rate", "Pressure rate", nullptr, "mbar/h", "{{ value_json.rate }}",
       "mdi:chart-line-variant"},
      {"sensor", "active_alerts", "Active alerts", nullptr, nullptr, "{{ value_json.active }}",
       "mdi:alert-outline"},
      {"binary_sensor", "any_alert", "Alert", nullptr, nullptr,
       "{{ 'ON' if value_json.active != 'none' else 'OFF' }}", "mdi:bell-alert"},
      {"binary_sensor", "rising_alert", "Rising alert", nullptr, nullptr,
       "{{ 'ON' if value_json.rising else 'OFF' }}", "mdi:trending-up"},
      {"binary_sensor", "falling_alert", "Falling alert", nullptr, nullptr,
       "{{ 'ON' if value_json.falling else 'OFF' }}", "mdi:trending-down"},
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
    if (strcmp(e.key, "pressure_rate") == 0) d["suggested_display_precision"] = 2;
    addDevice(d);
    publishJson(prefix + "/" + e.comp + "/pressuremon_" + deviceId + "/" + e.key + "/config", d,
                true);
  }

  // Remove the entity used by earlier firmware
  mqtt.publish((prefix + "/sensor/pressuremon_" + deviceId + "/alert_state/config").c_str(), "", true);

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
  addDevice(d);
  publishJson(prefix + "/event/pressuremon_" + deviceId + "/alert_event/config", d, true);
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
  base = cfg.mqttBase.length() ? cfg.mqttBase : String("pressuremon/") + deviceId;
  devName = cfg.deviceName;
}

void onMessage(char* topic, byte* payload, unsigned int len) {
  // HA restarted: re-announce so entities come back immediately
  if (String(topic) == prefix + "/status" && len == 6 && memcmp(payload, "online", 6) == 0) {
    discoveryPending = true;
  }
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
    setStatus(enabled ? "connecting" : "disabled");
  }

  if (!enabled) {
    isConnected = false;
    AlertEvent drop;
    while (xQueueReceive(evq, &drop, 0) == pdTRUE) {}
    return;
  }
  if (WiFi.status() != WL_CONNECTED) {
    isConnected = false;
    return;
  }

  if (!mqtt.connected()) {
    isConnected = false;
    if (lastAttempt && millis() - lastAttempt < 15000) return;
    lastAttempt = millis();
    String cid = "pressuremon-" + deviceId;
    String will = base + "/status";
    bool ok = mqtt.connect(cid.c_str(), user.length() ? user.c_str() : nullptr,
                           user.length() ? pass.c_str() : nullptr, will.c_str(), 0, true,
                           "offline");
    if (!ok) {
      setStatus("connect failed (rc=" + String(mqtt.state()) + ")");
      return;
    }
    mqtt.publish(will.c_str(), "online", true);
    mqtt.subscribe((prefix + "/status").c_str());
    discoveryPending = true;
    setStatus("connected to " + host);
    Serial.println("[mqtt] connected");
  }
  isConnected = true;
  mqtt.loop();

  if (discoveryPending) {
    discoveryPending = false;
    publishDiscovery();
    statePending = true;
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
    publishJson(base + "/state", d, true);
  }

  AlertEvent ev;
  while (xQueueReceive(evq, &ev, 0) == pdTRUE) {
    JsonDocument d;
    d["event_type"] = Notify::eventType(ev);
    d["rule"] = ev.rule;
    d["rule_type"] = ev.isLevel ? "level" : "rate";
    d["reminder"] = ev.kind == AlertKind::Reminder;
    d["value"] = ev.value;
    d["threshold"] = ev.threshold;
    d["pressure"] = ev.pressure;
    d["window_min"] = ev.windowMin;
    d["title"] = Notify::title(ev, devName);
    d["message"] = Notify::message(ev);
    publishJson(base + "/event", d, false);
  }
}

}  // namespace MqttHA
