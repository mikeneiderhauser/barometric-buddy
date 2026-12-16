#include "WebUI.h"

#include <ArduinoJson.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <Update.h>
#include <WiFi.h>
#include <time.h>

#include <memory>
#include <sdkconfig.h>

#include "AlertEngine.h"
#include "Config.h"
#include "History.h"
#include "Led.h"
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
  d["led"] = Led::stateName();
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

// CSV export, streamed in chunks: day files first, then the newest records that are only in RAM.
// GET /api/export.csv?days=N (default 30, max 365). Sea-level uses the current altitude setting.
struct ExportState {
  uint32_t fromT = 0, toT = 0, day = 0, lastDay = 0, lastT = 0;
  size_t offset = 0;      // byte offset in the current day file
  bool header = true, filesDone = false, done = false;
  float altM = 0;
  String carry;           // formatted text that didn't fit in the previous chunk
};

void csvLine(ExportState& st, const HistRec& rec) {
  char utc[24], local[24], line[128];
  time_t t = rec.t;
  struct tm tmv;
  gmtime_r(&t, &tmv);
  strftime(utc, sizeof(utc), "%Y-%m-%dT%H:%M:%SZ", &tmv);
  localtime_r(&t, &tmv);
  strftime(local, sizeof(local), "%Y-%m-%d %H:%M:%S", &tmv);
  float sl = st.altM != 0 ? rec.p / powf(1.0f - st.altM / 44330.0f, 5.255f) : rec.p;
  auto num = [](char* out, size_t n, float v, int dec) {
    if (isnan(v)) out[0] = 0;
    else snprintf(out, n, "%.*f", dec, v);
  };
  char p[16], s[16], tc[16], rh[16];
  num(p, sizeof(p), rec.p, 2);
  num(s, sizeof(s), sl, 2);
  num(tc, sizeof(tc), rec.tc, 1);
  num(rh, sizeof(rh), rec.rh, 1);
  snprintf(line, sizeof(line), "%lu,%s,%s,%s,%s,%s,%s\n", (unsigned long)rec.t, utc, local, p, s, tc, rh);
  st.carry += line;
  st.lastT = rec.t;
}

// Fill st.carry with roughly one chunk of lines. Returns false when there is nothing left.
bool csvRefill(ExportState& st) {
  HistRec buf[32];
  if (st.header) {
    st.header = false;
    st.carry += "epoch,time_utc,time_local,pressure_mbar,sea_level_mbar,temperature_c,humidity_pct\n";
    return true;
  }
  while (!st.filesDone) {
    if (st.day > st.lastDay) {
      st.filesDone = true;
      break;
    }
    size_t n = History::readDayChunk(st.day, st.offset, buf, 32);
    if (n == 0) {  // end of this day (or no file)
      st.day++;
      st.offset = 0;
      continue;
    }
    st.offset += n * sizeof(HistRec);
    for (size_t i = 0; i < n; i++)
      if (buf[i].t >= st.fromT && buf[i].t <= st.toT && buf[i].t > st.lastT) csvLine(st, buf[i]);
    if (st.carry.length()) return true;
  }
  size_t n = History::ramSince(st.lastT, buf, 32);
  for (size_t i = 0; i < n; i++) {
    if (buf[i].t >= st.fromT && buf[i].t <= st.toT) csvLine(st, buf[i]);
    st.lastT = buf[i].t;  // always advance, so records after toT can't loop forever
  }
  return n > 0;
}

void handleExport(AsyncWebServerRequest* r) {
  if (!timeValid()) {
    r->send(503, "text/plain", "Clock not synced yet");
    return;
  }
  uint32_t days = 30;
  if (r->hasParam("days")) days = r->getParam("days")->value().toInt();
  if (days < 1) days = 1;
  if (days > 365) days = 365;
  auto st = std::make_shared<ExportState>();
  uint32_t now = nowEpoch();
  st->toT = now;
  st->fromT = now - days * 86400;
  st->day = st->fromT / 86400;
  st->lastDay = now / 86400;
  {
    Lock l(cfgMutex);
    st->altM = cfg.altitudeM;
  }
  AsyncWebServerResponse* resp = r->beginChunkedResponse(
      "text/csv", [st](uint8_t* out, size_t maxLen, size_t) -> size_t {
        if (st->done) return 0;
        while (st->carry.length() < maxLen && csvRefill(*st)) {
          if (st->carry.length() >= 1024) break;  // keep each callback short
        }
        if (st->carry.isEmpty()) {
          st->done = true;
          return 0;
        }
        size_t n = st->carry.length() < maxLen ? st->carry.length() : maxLen;
        memcpy(out, st->carry.c_str(), n);
        st->carry.remove(0, n);
        return n;
      });
  char name[96];
  time_t t = now;
  struct tm tmv;
  localtime_r(&t, &tmv);
  char date[12];
  strftime(date, sizeof(date), "%Y%m%d", &tmv);
  snprintf(name, sizeof(name), "attachment; filename=\"pressuremon-%s-%s.csv\"", deviceId.c_str(), date);
  resp->addHeader("Content-Disposition", name);
  resp->addHeader("Cache-Control", "no-store");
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
  server.on("/api/export.csv", HTTP_GET, handleExport);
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
        g_otaLastMs = millis();  // status LED shows the update in progress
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
