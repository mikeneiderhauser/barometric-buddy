#include "Notify.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <memory>

#include "Config.h"
#include "EventLog.h"
#include "MqttHA.h"
#include "Net.h"
#include "Shared.h"

namespace {
QueueHandle_t queue = nullptr;
SemaphoreHandle_t statusMutex = nullptr;
String statusText = "No notifications sent yet";

String signedRate(float r) { return (r >= 0 ? "+" : "") + String(r, 2); }

int postJson(const String& url, const String& body, const String& bearer) {
  // client must outlive http (declared first => destroyed last)
  std::unique_ptr<WiFiClient> client;
  if (url.startsWith("https://")) {
    auto* s = new WiFiClientSecure();
    // No CA pinning: keeps the build simple and survives certificate rotation.
    s->setInsecure();
    client.reset(s);
  } else {
    client.reset(new WiFiClient());
  }
  std::unique_ptr<Lock> tls;
  if (url.startsWith("https://")) tls.reset(new Lock(tlsMutex));  // one TLS connection at a time
  HTTPClient http;
  if (!http.begin(*client, url)) return -1;
  http.setTimeout(10000);
  http.addHeader("Content-Type", "application/json");
  if (bearer.length()) http.addHeader("Authorization", "Bearer " + bearer);
  int code = http.POST(body);
  http.end();
  return code;
}

int postWithRetry(const String& url, const String& body, const String& bearer) {
  int code = -1;
  for (int attempt = 0; attempt < 3; attempt++) {
    code = postJson(url, body, bearer);
    if (code >= 200 && code < 300) return code;
    if (code >= 400 && code < 500 && code != 429) return code;  // bad topic/token/URL: retrying won't help
    vTaskDelay(pdMS_TO_TICKS(5000 * (attempt + 1)));
  }
  return code;
}

String codeText(int code) {
  if (code >= 200 && code < 300) return "ok";
  if (code < 0) return "failed (" + HTTPClient::errorToString(code) + ")";
  return "HTTP " + String(code);
}

void setStatus(const String& s) {
  Lock l(statusMutex);
  statusText = s;
}

void task(void*) {
  AlertEvent ev;
  for (;;) {
    if (xQueueReceive(queue, &ev, portMAX_DELAY) != pdTRUE) continue;

    for (int i = 0; i < 120 && !Net::ready(); i++) vTaskDelay(pdMS_TO_TICKS(1000));
    if (!ev.t && timeValid()) ev.t = nowEpoch();  // queued before NTP sync: use the send time
    if (!Net::ready()) {
      setStatus(formatLocalTime(ev.t) + " " + String(ev.rule) + ": no Wi-Fi, not sent");
      String name;
      {
        Lock l(cfgMutex);
        name = cfg.deviceName;
      }
      EventLog::add(ev.t, Notify::eventType(ev), Notify::title(ev, name), Notify::message(ev), "no Wi-Fi, not sent",
                    ev.simulated);
      continue;
    }

    const bool sys = ev.kind == AlertKind::System;
    bool nEn, dEn, wEn, mEn;
    String nServer, nTopic, nToken, dUrl, wUrl, name;
    {
      Lock l(cfgMutex);
      nTopic = sys && cfg.ntfySysTopic.length() ? cfg.ntfySysTopic : cfg.ntfyTopic;
      nEn = cfg.ntfyEnabled && nTopic.length() && (ev.dests & DEST_NTFY) && (!sys || cfg.ntfySystem);
      nServer = cfg.ntfyServer;
      nToken = cfg.ntfyToken;
      dEn = cfg.discordEnabled && cfg.discordUrl.length() && (ev.dests & DEST_DISCORD);
      dUrl = cfg.discordUrl;
      wEn = cfg.webhookEnabled && cfg.webhookUrl.length() && (ev.dests & DEST_WEBHOOK);
      wUrl = cfg.webhookUrl;
      mEn = cfg.mqttEnabled && (ev.dests & DEST_HA);
      name = cfg.deviceName;
    }
    if (sys) dEn = wEn = false;  // system messages: ntfy (system topic) and the HA event entity only
    if (ev.kind == AlertKind::Summary) mEn = false;  // HA has the data itself

    String title = Notify::title(ev, name);
    String msg = Notify::message(ev);
    String results;
    auto addResult = [&](const char* sink, const String& r) {
      if (results.length()) results += ", ";
      results += sink;
      results += " ";
      results += r;
    };

    if (nEn) {
      JsonDocument d;
      d["topic"] = nTopic;
      d["title"] = title;
      d["message"] = msg;
      bool urgent = ev.kind == AlertKind::Alert || ev.kind == AlertKind::Reminder || sys ||
                    ev.kind == AlertKind::Test || ev.kind == AlertKind::Summary;  // test: 3 or 5; summary: 2
      d["priority"] = urgent ? ev.priority : 3;
      // Tapping the notification opens the dashboard (works when the phone is on the same network)
      // With "hide network details" the link uses the mDNS name instead of the IP address
      if (WiFi.status() == WL_CONNECTED)
        d["click"] = "http://" + (cfg.hideNet ? Net::hostname() + ".local" : WiFi.localIP().toString()) + "/" +
                     (sys && !strcmp(ev.rule, "Update available") ? "#update" : "");  // opens the firmware card
      JsonArray tags = d["tags"].to<JsonArray>();
      if (sys || ev.kind == AlertKind::Summary) tags.add(ev.tag[0] ? ev.tag : "information_source");
      else if (ev.kind == AlertKind::Cleared) tags.add("white_check_mark");
      else if (ev.kind == AlertKind::Test) tags.add(ev.priority >= 5 ? "rotating_light" : "test_tube");
      else if (ev.dir > 0) tags.add(ev.isLevel ? "arrow_up" : "chart_with_upwards_trend");
      else tags.add(ev.isLevel ? "arrow_down" : "chart_with_downwards_trend");
      String body;
      serializeJson(d, body);
      // ntfy JSON publishing: POST to the server root with "topic" in the body
      addResult("ntfy", codeText(postWithRetry(nServer, body, nToken)));
    }

    if (dEn) {
      JsonDocument d;
      d["username"] = name;
      d["content"] = "**" + title + "**\n" + msg;
      String body;
      serializeJson(d, body);
      addResult("discord", codeText(postWithRetry(dUrl, body, "")));
    }

    if (wEn) {
      JsonDocument d;
      d["device"] = name;
      d["id"] = deviceId;
      d["event"] = Notify::eventType(ev);
      d["rule"] = ev.rule;
      d["rule_type"] = !ev.isLevel ? "rate" : (ev.metric == 1 ? "temp" : (ev.metric == 2 ? "hum" : (ev.metric == 3 ? "local" : "level")));
      d["value"] = ev.value;
      d["threshold"] = ev.threshold;
      d["pressure"] = ev.pressure;
      d["temperature_c"] = ev.tempC;
      d["humidity_pct"] = ev.humidity;
      d["priority"] = ev.priority;
      d["reminder"] = ev.kind == AlertKind::Reminder;
      d["simulated"] = ev.simulated;
      d["window_min"] = ev.windowMin;
      d["time"] = ev.t;
      d["title"] = title;
      d["message"] = msg;
      String body;
      serializeJson(d, body);
      addResult("webhook", codeText(postWithRetry(wUrl, body, "")));
    }

    if (mEn) addResult("home assistant", MqttHA::connected() ? "queued" : "offline (will retry)");
    if (!results.length()) results = "no destinations enabled";

    // A system message that ntfy didn't send keeps the last alert's status line
    if (!sys || nEn)
      setStatus(formatLocalTime(ev.t) + " " + String(ev.rule) + " (" + Notify::eventType(ev) + "): " + results);
    EventLog::add(ev.t, Notify::eventType(ev), title, msg, results, ev.simulated);
    Serial.println("[notify] " + results);
  }
}
}  // namespace

namespace Notify {

void begin() {
  statusMutex = xSemaphoreCreateMutex();
  queue = xQueueCreate(8, sizeof(AlertEvent));
  xTaskCreatePinnedToCore(task, "notify", 12288, nullptr, 1, nullptr, 0);
}

void dispatch(const AlertEvent& ev) {
  if (queue && xQueueSend(queue, &ev, 0) != pdTRUE)
    Serial.printf("[notify] queue full, dropped '%s'\n", ev.rule);
  MqttHA::queueEvent(ev);
}

void system(const char* title, const String& text, uint8_t priority, const char* tag) {
  AlertEvent ev{};
  ev.kind = AlertKind::System;
  ev.priority = priority < 1 ? 1 : (priority > 5 ? 5 : priority);
  ev.dests = DEST_NTFY | DEST_HA;  // ntfy (if system messages are on) and the HA event entity
  ev.value = ev.threshold = ev.pressure = ev.tempC = ev.humidity = NAN;
  ev.t = timeValid() ? nowEpoch() : 0;
  strlcpy(ev.rule, title, sizeof(ev.rule));
  strlcpy(ev.text, text.c_str(), sizeof(ev.text));
  strlcpy(ev.tag, tag ? tag : "", sizeof(ev.tag));
  Serial.printf("[notify] system: %s: %s\n", ev.rule, ev.text);
  if (queue && xQueueSend(queue, &ev, 0) != pdTRUE) Serial.println("[notify] queue full, dropped system message");
  MqttHA::queueEvent(ev);  // HA event "system" (kept until MQTT connects)
}

void summary(const String& text) {
  AlertEvent ev{};
  ev.kind = AlertKind::Summary;
  ev.priority = 2;
  ev.dests = DEST_NTFY | DEST_DISCORD | DEST_WEBHOOK;
  ev.value = ev.threshold = NAN;
  ev.pressure = live.pressure;
  ev.tempC = live.tempC;
  ev.humidity = live.humidity;
  ev.t = timeValid() ? nowEpoch() : 0;
  strlcpy(ev.rule, "Daily summary", sizeof(ev.rule));
  strlcpy(ev.text, text.c_str(), sizeof(ev.text));
  strlcpy(ev.tag, "bar_chart", sizeof(ev.tag));
  Serial.printf("[notify] summary: %s\n", ev.text);
  if (queue && xQueueSend(queue, &ev, 0) != pdTRUE) Serial.println("[notify] queue full, dropped summary");
}

String status() {
  Lock l(statusMutex);
  return statusText;
}

const char* eventType(const AlertEvent& ev) {
  if (ev.kind == AlertKind::Test) return "test";
  if (ev.kind == AlertKind::System) return "system";
  if (ev.kind == AlertKind::Summary) return "summary";
  if (ev.kind == AlertKind::Cleared) return "cleared";
  if (ev.isLevel) return ev.dir > 0 ? "above" : "below";
  return ev.dir > 0 ? "rising" : "falling";
}

String title(const AlertEvent& ev, const String& deviceName) {
  const String name = ev.simulated ? "[SIM] " + deviceName : deviceName;
  switch (ev.kind) {
    case AlertKind::Test:
      return name + (ev.priority >= 5 ? ": urgent test notification" : ": test notification");
    case AlertKind::System: return name + " (" + deviceId + "): " + ev.rule;  // id: tells units apart on a fleet topic
    case AlertKind::Cleared: return name + ": " + ev.rule + " cleared";
    case AlertKind::Summary: return name + ": daily summary";
    case AlertKind::Reminder: return name + ": " + ev.rule + " (still active)";
    default: return name + ": " + ev.rule;
  }
}

// "21.6 °C / 70.9 °F", Fahrenheit first if that's the chosen unit
String tempText(float c) {
  String sc = String(c, 1) + " \xC2\xB0" "C", sf = String(c * 9.0f / 5.0f + 32.0f, 1) + " \xC2\xB0" "F";
  return cfg.tempF ? sf + " / " + sc : sc + " / " + sf;
}

String message(const AlertEvent& ev) {
  if (ev.kind == AlertKind::System || ev.kind == AlertKind::Summary) return ev.text;
  String p = isnan(ev.pressure) ? String("--") : String(ev.pressure, 1);
  if (ev.kind == AlertKind::Test) {
    String m = "Notifications are working. Now " + p + " mbar";
    if (!isnan(ev.tempC)) m += ", " + tempText(ev.tempC);
    if (!isnan(ev.humidity)) m += ", " + String(ev.humidity, 0) + " % RH";
    m += ", rate " + (isnan(ev.value) ? String("not available yet") : signedRate(ev.value) + " mbar/hr") + ".";
    if (ev.priority >= 5)
      m += "\nThis is how a priority 5 (urgent) alert arrives. If it didn't sound in Do Not Disturb or silent "
           "mode, allow ntfy to override Do Not Disturb in the phone's notification settings.";
    return m;
  }

  if (ev.isLevel && ev.metric == 1) {  // temperature, in both units
    String now = tempText(ev.value), thr = tempText(ev.threshold);
    if (ev.kind == AlertKind::Cleared) return "Temperature is back to " + now + ".";
    return "Temperature " + now + ", " + (ev.dir > 0 ? "above " : "below ") + thr + ".";
  }
  if (ev.isLevel && ev.metric == 2) {
    String now = String(ev.value, 0) + " % RH", thr = String(ev.threshold, 0) + " %";
    if (ev.kind == AlertKind::Cleared) return "Humidity is back to " + now + ".";
    return "Humidity " + now + ", " + (ev.dir > 0 ? "above " : "below ") + thr + ".";
  }
  if (ev.isLevel) {
    String lvl = String(ev.value, 1), what = ev.metric == 3 ? "Local pressure" : "Sea-level pressure";
    if (ev.kind == AlertKind::Cleared) return what + " is back to " + lvl + " mbar.";
    return what + " " + lvl + " mbar, " + (ev.dir > 0 ? "above " : "below ") +
           String(ev.threshold, 1) + " mbar.";
  }
  if (ev.kind == AlertKind::Cleared) {
    return String(ev.dir > 0 ? "Rise" : "Drop") + " has eased to " + signedRate(ev.value) +
           " mbar/hr.\nNow " + p + " mbar.";
  }
  return String(ev.dir > 0 ? "Rising " : "Falling ") + signedRate(ev.value) + " mbar/hr (alert at " +
         (ev.dir > 0 ? "+" : "-") + String(ev.threshold, 2) + " over " + String(ev.windowMin) +
         " min).\nNow " + p + " mbar.";
}

}  // namespace Notify
