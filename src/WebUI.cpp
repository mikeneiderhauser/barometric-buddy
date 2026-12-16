#include "WebUI.h"

#include <ArduinoJson.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <Update.h>
#include <WiFi.h>
#include <sdkconfig.h>

#include "AlertEngine.h"
#include "Config.h"
#include "History.h"
#include "MqttHA.h"
#include "Net.h"
#include "Notify.h"
#include "Sensors.h"
#include "Shared.h"
#include "web_ui.h"  // generated from web/index.html by tools/embed_ui.py

namespace {
AsyncWebServer server(80);
bool uploadAuthorized = false;
bool uploadWrongChip = false;  // image built for another chip (e.g. S3 firmware on a classic ESP32)

// The app image header (esp_image_header_t) holds the target chip id at bytes 12-13.
// Rejecting a mismatch keeps an S3 build from being flashed onto a classic ESP32 unit and vice versa.
bool imageMatchesChip(const uint8_t* data, size_t len) {
#ifdef CONFIG_IDF_FIRMWARE_CHIP_ID
  if (len < 14 || data[0] != 0xE9) return true;  // not an app header: let Update report the error
  uint16_t chip = data[12] | (data[13] << 8);
  return chip == CONFIG_IDF_FIRMWARE_CHIP_ID;
#else
  (void)data;
  (void)len;
  return true;
#endif
}

String adminPass() {
  Lock l(cfgMutex);
  return cfg.adminPass;
}

// Basic auth (user "admin") when an admin password is set.
bool checkAuth(AsyncWebServerRequest* r) {
  String pass = adminPass();
  if (pass.isEmpty()) return true;
  if (r->authenticate("admin", pass.c_str())) return true;
  r->requestAuthentication();
  return false;
}

void collectBody(AsyncWebServerRequest* r, uint8_t* data, size_t len, size_t index, size_t total) {
  if (total > 8192) return;
  if (index == 0) {
    r->_tempObject = malloc(total + 1);
    if (!r->_tempObject) return;
  }
  if (!r->_tempObject) return;
  memcpy(static_cast<uint8_t*>(r->_tempObject) + index, data, len);
  if (index + len == total) static_cast<char*>(r->_tempObject)[total] = 0;
}

void sendJson(AsyncWebServerRequest* r, JsonDocument& d, int code = 200) {
  String s;
  serializeJson(d, s);
  r->send(code, "application/json", s);
}

void sendOk(AsyncWebServerRequest* r, const char* extra = nullptr) {
  r->send(200, "application/json", extra ? extra : "{\"ok\":true}");
}

void putNum(JsonDocument& d, const char* k, float v, int dec) {
  if (isnan(v)) d[k] = nullptr;
  else d[k] = serialized(String(v, dec));
}

void handleStatus(AsyncWebServerRequest* r) {
  JsonDocument d;
  {
    Lock l(cfgMutex);
    d["name"] = cfg.deviceName;
    d["window"] = cfg.windowMin;
    d["authRequired"] = !cfg.adminPass.isEmpty();
    d["configured"] = !cfg.wifiSsid.isEmpty();
  }
  d["id"] = deviceId;
  d["fw"] = FW_VERSION;
  d["board"] = BOARD_MODEL;
  d["env"] = FW_ENV;
  d["uptime"] = millis() / 1000;
  d["ip"] = Net::ip();
  d["host"] = Net::hostname() + ".local";
  d["ap"] = Net::apActive();
  d["apSsid"] = Net::apSsid();
  d["wifi"] = Net::staConnected();
  d["ssid"] = WiFi.SSID();
  d["rssi"] = Net::staConnected() ? WiFi.RSSI() : 0;
  d["timeValid"] = timeValid();
  d["time"] = timeValid() ? formatLocalTime(nowEpoch()) : String("not synced");
  d["sensorOk"] = live.sensorOk;
  d["sensor"] = Sensors::describe();
  d["sensorWarn"] = Sensors::warning();
  putNum(d, "pressure", live.pressure, 2);
  putNum(d, "seaLevel", live.seaLevel, 2);
  putNum(d, "temp", live.tempC, 1);
  putNum(d, "hum", live.humidity, 1);
  d["rateValid"] = live.rateValid;
  if (live.rateValid) putNum(d, "rate", live.rate, 3);
  else d["rate"] = nullptr;
  d["active"] = AlertEngine::activeNames();
  AlertEngine::rulesJson(d["rules"].to<JsonArray>());
  d["mqtt"] = MqttHA::status();
  d["notify"] = Notify::status();
  d["heap"] = ESP.getFreeHeap();
  d["psram"] = ESP.getFreePsram();
  d["histRam"] = History::ramCount();
  d["histPending"] = History::pendingCount();
  {
    Lock l(fsMutex);
    d["fsUsed"] = LittleFS.usedBytes();
    d["fsTotal"] = LittleFS.totalBytes();
  }
  sendJson(r, d);
}

void handleHistory(AsyncWebServerRequest* r) {
  uint32_t hours = 24;
  if (r->hasParam("hours")) hours = r->getParam("hours")->value().toInt();
  if (hours < 1) hours = 1;
  if (hours > 24 * 365) hours = 24 * 365;
  AsyncResponseStream* resp = r->beginResponseStream("application/json");
  if (!timeValid()) {
    resp->print("{\"t\":[],\"p\":[],\"tc\":[],\"rh\":[]}");
  } else {
    uint32_t now = nowEpoch();
    History::writeJson(*resp, now - hours * 3600, now, 600);
  }
  r->send(resp);
}

void handleGetConfig(AsyncWebServerRequest* r) {
  if (!checkAuth(r)) return;
  JsonDocument d;
  ConfigStore::toJson(d, false);
  sendJson(r, d);
}

void handlePostConfig(AsyncWebServerRequest* r) {
  if (!checkAuth(r)) return;
  if (!r->_tempObject) {
    r->send(400, "application/json", "{\"ok\":false,\"error\":\"empty body\"}");
    return;
  }
  JsonDocument in;
  if (deserializeJson(in, static_cast<const char*>(r->_tempObject))) {
    r->send(400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
    return;
  }
  bool wifiChanged = false, netChanged = false;
  ConfigStore::fromJson(in.as<JsonVariantConst>(), false, wifiChanged, netChanged);
  bool saved = ConfigStore::save();
  if (wifiChanged) g_requestReboot = true;
  else g_requestReconfigure = true;
  JsonDocument out;
  out["ok"] = saved;
  out["reboot"] = wifiChanged;
  sendJson(r, out, saved ? 200 : 500);
}

void handleScan(AsyncWebServerRequest* r) {
  if (!checkAuth(r)) return;
  JsonDocument d;
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_FAILED) {
    WiFi.scanNetworks(true);
    d["scanning"] = true;
  } else if (n == WIFI_SCAN_RUNNING) {
    d["scanning"] = true;
  } else {
    d["scanning"] = false;
    JsonArray arr = d["networks"].to<JsonArray>();
    for (int i = 0; i < n; i++) {
      if (WiFi.SSID(i).isEmpty()) continue;
      JsonObject o = arr.add<JsonObject>();
      o["ssid"] = WiFi.SSID(i);
      o["rssi"] = WiFi.RSSI(i);
      o["open"] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    }
    WiFi.scanDelete();
  }
  sendJson(r, d);
}

void handleTest(AsyncWebServerRequest* r) {
  if (!checkAuth(r)) return;
  AlertEvent ev{};
  ev.kind = AlertKind::Test;
  ev.priority = 3;
  ev.dests = DEST_ALL;
  ev.windowMin = cfg.windowMin;
  ev.value = live.rateValid ? (float)live.rate : NAN;
  ev.pressure = live.pressure;
  ev.t = nowEpoch();
  strlcpy(ev.rule, "Test", sizeof(ev.rule));
  Notify::dispatch(ev);
  sendOk(r);
}

bool isOurHost(AsyncWebServerRequest* r) {
  String h = r->host();
  return h == Net::ip() || h == WiFi.softAPIP().toString() || h.startsWith(Net::hostname());
}
}  // namespace

namespace WebUI {

void begin() {
  server.on("/", HTTP_GET, [](AsyncWebServerRequest* r) {
    AsyncWebServerResponse* resp =
        r->beginResponse(200, "text/html", INDEX_HTML_GZ, INDEX_HTML_GZ_LEN);
    resp->addHeader("Content-Encoding", "gzip");
    resp->addHeader("Cache-Control", "no-cache");
    r->send(resp);
  });

  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/history", HTTP_GET, handleHistory);
  server.on("/api/config", HTTP_GET, handleGetConfig);
  server.on("/api/config", HTTP_POST, handlePostConfig, nullptr, collectBody);
  server.on("/api/scan", HTTP_GET, handleScan);
  server.on("/api/test", HTTP_POST, handleTest);

  server.on("/api/reboot", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (!checkAuth(r)) return;
    g_requestReboot = true;
    sendOk(r);
  });

  server.on("/api/clear-history", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (!checkAuth(r)) return;
    History::clearAll();
    sendOk(r);
  });

  server.on("/api/factory-reset", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (!checkAuth(r)) return;
    ConfigStore::factoryReset();
    g_requestReboot = true;
    sendOk(r);
  });

  // Firmware update: POST multipart with the .bin file
  server.on(
      "/update", HTTP_POST,
      [](AsyncWebServerRequest* r) {
        if (!uploadAuthorized) {
          r->requestAuthentication();
          return;
        }
        if (uploadWrongChip) {
          r->send(400, "application/json",
                  "{\"ok\":false,\"error\":\"firmware is for a different board (expected " FW_ENV ")\"}");
          return;
        }
        bool ok = Update.isFinished() && !Update.hasError();
        r->send(ok ? 200 : 500, "application/json",
                ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"update failed\"}");
        if (ok) g_requestReboot = true;
      },
      [](AsyncWebServerRequest* r, const String& filename, size_t index, uint8_t* data, size_t len,
         bool final) {
        if (index == 0) {
          String pass = adminPass();
          uploadAuthorized = pass.isEmpty() || r->authenticate("admin", pass.c_str());
          if (!uploadAuthorized) return;
          Serial.printf("[ota] receiving %s\n", filename.c_str());
          uploadWrongChip = !imageMatchesChip(data, len);
          if (uploadWrongChip) {
            Serial.println("[ota] rejected: image is for a different chip (expected " FW_ENV ")");
            return;
          }
          if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) Update.printError(Serial);
        }
        if (!uploadAuthorized || uploadWrongChip) return;
        if (len && Update.write(data, len) != len) Update.printError(Serial);
        if (final) {
          if (Update.end(true)) Serial.printf("[ota] done, %u bytes\n", (unsigned)(index + len));
          else Update.printError(Serial);
        }
      });

  // Captive portal: send any foreign host to the setup page while the AP is up
  server.onNotFound([](AsyncWebServerRequest* r) {
    if (Net::apActive() && !isOurHost(r)) {
      r->redirect("http://192.168.4.1/");
      return;
    }
    r->send(404, "text/plain", "Not found");
  });

  server.begin();
  Serial.println("[web] server started");
}

}  // namespace WebUI
