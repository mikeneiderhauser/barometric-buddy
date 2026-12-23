#include "WebUI.h"

#include <ArduinoJson.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <Update.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <time.h>

#include <memory>
#include <algorithm>
#include <vector>
#include <sdkconfig.h>
#include <esp_core_dump.h>
#include <esp_app_desc.h>
#include <esp_flash.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>

#include "AlertEngine.h"
#include "Config.h"
#include "EventLog.h"
#include "FwUpdate.h"
#include "Geo.h"
#include "History.h"
#include "Led.h"
#include "MqttHA.h"
#include "Net.h"
#include "Notify.h"
#include "Peers.h"
#include "Sensors.h"
#include "Shared.h"
#include "web_ui.h"  // generated from web/index.html by tools/embed_ui.py

namespace {
AsyncWebServer server(80);
bool uploadAuthorized = false;
bool uploadForbidden = false;
bool uploadWrongChip = false;  // image built for another chip (e.g. S3 firmware on a classic ESP32)
bool uploadBusy = false;       // an install from GitHub is running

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

// Login lockout (like net2rf-led): 5 wrong passwords from one address lock it out for 30 s.
// Only the AsyncTCP task calls these, so no lock is needed.
struct AuthFails {
  uint32_t ip = 0;
  uint8_t n = 0;
  uint32_t untilMs = 0, lastMs = 0;
};
AuthFails fails[8];
constexpr uint8_t MAX_FAILS = 5;
constexpr uint32_t LOCK_MS = 30000;

AuthFails* failsFor(uint32_t ip, bool create) {
  AuthFails* oldest = &fails[0];
  for (AuthFails& f : fails) {
    if (f.ip == ip && f.n) return &f;
    if (f.lastMs < oldest->lastMs) oldest = &f;
  }
  if (!create) return nullptr;
  *oldest = AuthFails();
  oldest->ip = ip;
  return oldest;
}

// Seconds this address is still locked out, 0 if not.
uint32_t lockedFor(AsyncWebServerRequest* r) {
  AuthFails* f = failsFor(r->client()->remoteIP(), false);
  if (!f || !f->untilMs) return 0;
  int32_t left = (int32_t)(f->untilMs - millis());
  if (left <= 0) {
    *f = AuthFails();  // lock expired: start counting again
    return 0;
  }
  return (left + 999) / 1000;
}

// Checks the password; counts a wrong one (a request without credentials is the browser asking).
bool passwordOk(AsyncWebServerRequest* r, const String& pass) {
  uint32_t ip = r->client()->remoteIP();
  if (r->authenticate("admin", pass.c_str())) {
    if (AuthFails* f = failsFor(ip, false)) *f = AuthFails();
    return true;
  }
  if (r->hasHeader("Authorization")) {
    AuthFails* f = failsFor(ip, true);
    f->lastMs = millis();
    if (++f->n >= MAX_FAILS) {
      f->untilMs = millis() + LOCK_MS;
      Serial.printf("[web] %s locked out for %lu s after %u wrong passwords\n",
                    r->client()->remoteIP().toString().c_str(), (unsigned long)(LOCK_MS / 1000), f->n);
    }
  }
  return false;
}

void sendLocked(AsyncWebServerRequest* r, uint32_t secs) {
  AsyncWebServerResponse* resp = r->beginResponse(
      429, "application/json", "{\"ok\":false,\"error\":\"too many wrong passwords, try again shortly\"}");
  resp->addHeader("Retry-After", String(secs));
  r->send(resp);
}

// Basic auth (user "admin") when an admin password is set.
bool checkAuth(AsyncWebServerRequest* r) {
  String pass = adminPass();
  if (pass.isEmpty()) return true;
  if (uint32_t s = lockedFor(r)) {
    sendLocked(r, s);
    return false;
  }
  if (passwordOk(r, pass)) return true;
  if (uint32_t s = lockedFor(r)) {  // that was the 5th wrong one
    sendLocked(r, s);
    return false;
  }
  r->requestAuthentication();
  return false;
}

// Host the request was addressed to is one of ours (IP, setup AP, barobuddy-<id>[.local/.lan...]).
// Blocks DNS rebinding: an attacker's domain pointed at our IP carries the attacker's Host header.
bool hostAllowed(AsyncWebServerRequest* r) {
  String h = r->host();
  int colon = h.indexOf(':');
  if (colon >= 0) h = h.substring(0, colon);
  h.toLowerCase();
  if (h.isEmpty()) return true;  // HTTP/1.0 clients; browsers always send Host
  return h == Net::ip() || h == "192.168.4.1" || h == WiFi.softAPIP().toString() ||
         h.startsWith(Net::hostname()) || h == ONBOARD_HOST || h == ONBOARD_HOST ".local";
}

// Every request that reads settings or changes something: our Host, plus (for changes) the X-PM
// header. Browsers can't add a custom header cross-site without a CORS preflight, which we never
// approve, so a malicious page can't reset, reconfigure or flash the device. Then basic auth.
bool guard(AsyncWebServerRequest* r, bool changes) {
  if (!hostAllowed(r) || (changes && !r->hasHeader("X-PM"))) {
    r->send(403, "application/json", "{\"ok\":false,\"error\":\"forbidden\"}");
    return false;
  }
  return checkAuth(r);
}

void collectBody(AsyncWebServerRequest* r, uint8_t* data, size_t len, size_t index, size_t total) {
  if (total > 16384) return;  // settings with 12 rules are ~6 KB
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

// ---- Crash report: the core dump the panic handler (crash or task watchdog) wrote to flash ----
// Summary as JSON (task, PC, backtrace, the crashing build's ELF SHA-256); the raw dump for
// `esp-coredump info_corefile -c <dump> <firmware.elf>`. An OTA update keeps it; the next crash replaces it.
// Partition table, read-only: tells a unit switched from ESPHome (60 KB file system, no core dump partition)
// from one flashed with this firmware's own table.
void handlePartitions(AsyncWebServerRequest* r) {
  if (!guard(r, false)) return;
  struct Part {
    const char* label;
    uint32_t addr, size;
  };
  // ESPHome's 4 MB table (Arduino framework) and this firmware's partitions_4mb.csv
  static const Part ESPHOME[] = {{"nvs", 0x9000, 0x5000},      {"otadata", 0xE000, 0x2000},
                                 {"app0", 0x10000, 0x1C0000},  {"app1", 0x1D0000, 0x1C0000},
                                 {"eeprom", 0x390000, 0x1000}, {"spiffs", 0x391000, 0xF000}};
  static const Part OURS_4MB[] = {{"nvs", 0x9000, 0x5000},       {"otadata", 0xE000, 0x2000},
                                  {"app0", 0x10000, 0x1C0000},   {"app1", 0x1D0000, 0x1C0000},
                                  {"spiffs", 0x390000, 0x60000}, {"coredump", 0x3F0000, 0x10000}};
  JsonDocument d;
  const esp_partition_t* run = esp_ota_get_running_partition();
  if (run) d["running"] = run->label;
  std::vector<Part> have;
  JsonArray a = d["partitions"].to<JsonArray>();
  esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, nullptr);
  for (; it; it = esp_partition_next(it)) {
    const esp_partition_t* p = esp_partition_get(it);
    JsonObject o = a.add<JsonObject>();
    o["label"] = p->label;
    o["type"] = p->type == ESP_PARTITION_TYPE_APP ? "app" : "data";
    o["subtype"] = p->subtype;
    char hex[12];
    snprintf(hex, sizeof(hex), "0x%lX", (unsigned long)p->address);
    o["addr"] = hex;
    o["size"] = p->size;
    have.push_back({p->label, p->address, p->size});
  }
  esp_partition_iterator_release(it);
  std::sort(have.begin(), have.end(), [](const Part& x, const Part& y) { return x.addr < y.addr; });
  auto same = [&](const Part* want, size_t n) {
    if (have.size() != n) return false;
    for (size_t i = 0; i < n; i++)
      if (strcmp(have[i].label, want[i].label) || have[i].addr != want[i].addr || have[i].size != want[i].size)
        return false;
    return true;
  };
  d["layout"] = same(ESPHOME, 6) ? "esphome" : same(OURS_4MB, 6) ? "barobuddy-4mb" : "other";
  uint32_t flash = 0;
  esp_flash_get_size(nullptr, &flash);
  d["flash"] = flash;
  sendJson(r, d);
}

void handleCrash(AsyncWebServerRequest* r) {
  if (!guard(r, false)) return;
  JsonDocument d;
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH && CONFIG_ESP_COREDUMP_DATA_FORMAT_ELF
  size_t addr = 0, size = 0;
  esp_err_t e = esp_core_dump_image_get(&addr, &size);
  d["present"] = e == ESP_OK;
  if (e == ESP_OK) {
    d["size"] = size;
    d["valid"] = esp_core_dump_image_check() == ESP_OK;
    std::unique_ptr<esp_core_dump_summary_t> s(new esp_core_dump_summary_t());
    if (esp_core_dump_get_summary(s.get()) == ESP_OK) {
      d["task"] = s->exc_task;
      char hex[11];
      snprintf(hex, sizeof(hex), "0x%08lx", (unsigned long)s->exc_pc);
      d["pc"] = hex;
      d["elfSha"] = (const char*)s->app_elf_sha256;
#if __XTENSA__
      d["cause"] = s->ex_info.exc_cause;
      snprintf(hex, sizeof(hex), "0x%08lx", (unsigned long)s->ex_info.exc_vaddr);
      d["vaddr"] = hex;
      JsonArray bt = d["backtrace"].to<JsonArray>();
      for (uint32_t i = 0; i < s->exc_bt_info.depth && i < 16; i++) {
        snprintf(hex, sizeof(hex), "0x%08lx", (unsigned long)s->exc_bt_info.bt[i]);
        bt.add(hex);
      }
      d["btCorrupted"] = s->exc_bt_info.corrupted;
#endif
    }
    char reason[160] = "";
    if (esp_core_dump_get_panic_reason(reason, sizeof(reason)) == ESP_OK) d["reason"] = reason;
  }
#else
  d["present"] = false;
  d["error"] = "core dump to flash not enabled in this build";
#endif
  char me[65];
  esp_app_get_elf_sha256(me, sizeof(me));
  d["runningElfSha"] = me;
  sendJson(r, d);
}

void handleCrashDump(AsyncWebServerRequest* r) {
  if (!guard(r, false)) return;
  size_t addr = 0, size = 0;
  if (esp_core_dump_image_get(&addr, &size) != ESP_OK || !size) {
    r->send(404, "application/json", "{\"ok\":false,\"error\":\"no core dump\"}");
    return;
  }
  AsyncWebServerResponse* res = r->beginResponse(
      "application/octet-stream", size, [addr, size](uint8_t* buf, size_t maxLen, size_t index) -> size_t {
        size_t n = std::min(maxLen, size - index);
        if (n > 1024) n = 1024;
        return esp_flash_read(nullptr, buf, addr + index, n) == ESP_OK ? n : 0;
      });
  res->addHeader("Content-Disposition", "attachment; filename=\"barobuddy-" + deviceId + "-coredump.elf\"");
  r->send(res);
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
  d["ipMode"] = Net::ipMode();
  if (Net::staConnected()) {
    d["gw"] = WiFi.gatewayIP().toString();
    d["mask"] = WiFi.subnetMask().toString();
    d["dns"] = WiFi.dnsIP(0).toString();
  }
  d["timeValid"] = timeValid();
  d["time"] = timeValid() ? formatLocalTime(nowEpoch()) : String("not synced");
  d["sensorOk"] = live.sensorOk;
  d["sensor"] = Sensors::describe();
  d["sensorWarn"] = Sensors::warning();
  putNum(d, "pressure", live.pressure, 2);
  putNum(d, "seaLevel", live.seaLevel, 2);
  putNum(d, "temp", live.tempC, 1);
  putNum(d, "hum", live.humidity, 1);
  d["tempF"] = cfg.tempF;
  d["alt"] = cfg.altitudeM;
  Geo::statusJson(d["geo"].to<JsonObject>());
  FwUpdate::statusJson(d["upd"].to<JsonObject>());
  d["rateValid"] = live.rateValid;
  if (live.rateValid) putNum(d, "rate", live.rate, 3);
  else d["rate"] = nullptr;
  {
    // 3-hour pressure tendency (the classic barometer reading), as the change over 3 h in mbar
    float r3;
    if (timeValid() && History::computeRate(nowEpoch(), 180, r3)) putNum(d, "tend3h", r3 * 3, 2);
  }
  d["active"] = AlertEngine::activeNames();
  AlertEngine::simJson(d["sim"].to<JsonObject>());
  AlertEngine::rulesJson(d["rules"].to<JsonArray>());
  d["mqtt"] = MqttHA::status();
  d["notify"] = Notify::status();
  d["evSeq"] = EventLog::seq();
  d["led"] = Led::stateName();
  d["heap"] = ESP.getFreeHeap();
  d["heapMax"] = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);  // a TLS connection needs ~40 KB in one piece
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
  if (hours > 24 * 31) hours = 24 * 31;  // chart reads day files in this task; longer ranges: CSV export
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
  char utc[24], local[24], line[160];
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
  char p[16], s[16], tc[16], tf[16], rh[16];
  num(p, sizeof(p), rec.p, 2);
  num(s, sizeof(s), sl, 2);
  num(tc, sizeof(tc), rec.tc, 1);
  num(tf, sizeof(tf), rec.tc * 9.0f / 5.0f + 32.0f, 1);
  num(rh, sizeof(rh), rec.rh, 1);
  snprintf(line, sizeof(line), "%lu,%s,%s,%s,%s,%s,%s,%s\n", (unsigned long)rec.t, utc, local, p, s, tc, tf, rh);
  st.carry += line;
  st.lastT = rec.t;
}

// Fill st.carry with roughly one chunk of lines. Returns false when there is nothing left.
bool csvRefill(ExportState& st) {
  HistRec buf[32];
  if (st.header) {
    st.header = false;
    st.carry += "epoch,time_utc,time_local,pressure_mbar,sea_level_mbar,temperature_c,temperature_f,humidity_pct\n";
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
  snprintf(name, sizeof(name), "attachment; filename=\"barobuddy-%s-%s.csv\"", deviceId.c_str(), date);
  resp->addHeader("Content-Disposition", name);
  resp->addHeader("Cache-Control", "no-store");
  r->send(resp);
}

void handleGetConfig(AsyncWebServerRequest* r) {
  if (!guard(r, false)) return;
  JsonDocument d;
  ConfigStore::toJson(d, false);
  sendJson(r, d);
}

void handlePostConfig(AsyncWebServerRequest* r) {
  if (!guard(r, true)) return;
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
  // Saved from the home network (not the setup AP): the unit is set up, so it stops claiming barobuddy.local
  if (r->client() && r->client()->localIP() != WiFi.softAPIP() && Net::staConnected()) Net::markSetupDone();
  bool saved = ConfigStore::save();
  if (wifiChanged) g_requestReboot = true;
  else g_requestReconfigure = true;
  JsonDocument out;
  out["ok"] = saved;
  out["reboot"] = wifiChanged;
  sendJson(r, out, saved ? 200 : 500);
}

// ---- File browser: list, download, delete (LittleFS) ----
bool safePath(const String& p) {
  return p.length() > 1 && p.length() < 64 && p[0] == '/' && p.indexOf("..") < 0 && p.indexOf('\\') < 0;
}

void listDir(const char* dir, JsonArray out) {
  File d = LittleFS.open(dir);
  if (!d || !d.isDirectory()) return;
  std::vector<String> subdirs;
  for (File f = d.openNextFile(); f; f = d.openNextFile()) {
    String path = String(dir) + (strcmp(dir, "/") ? "/" : "") + f.name();
    if (f.isDirectory()) subdirs.push_back(path);
    else {
      JsonObject o = out.add<JsonObject>();
      o["path"] = path;
      o["size"] = f.size();
    }
    f.close();
  }
  d.close();
  for (const String& s : subdirs) listDir(s.c_str(), out);
}

void handleFiles(AsyncWebServerRequest* r) {
  if (!guard(r, false)) return;
  JsonDocument d;
  {
    Lock l(fsMutex);
    listDir("/", d["files"].to<JsonArray>());
    d["used"] = LittleFS.usedBytes();
    d["total"] = LittleFS.totalBytes();
  }
  d["secrets"] = !adminPass().isEmpty();  // config.json downloads include passwords only with a login
  sendJson(r, d);
}

struct FileState {
  String path;
  size_t offset = 0;
};

// GET /api/file?path=/x. config.json is generated from the live settings: passwords and tokens are
// included only when an admin password is set (otherwise anyone on the network could read them).
void handleFile(AsyncWebServerRequest* r) {
  if (!guard(r, false)) return;
  String path = r->hasParam("path") ? r->getParam("path")->value() : String();
  if (!safePath(path)) {
    r->send(400, "application/json", "{\"ok\":false,\"error\":\"bad path\"}");
    return;
  }
  String base = path.substring(path.lastIndexOf('/') + 1);
  char disp[112];
  if (path == "/config.json") {
    JsonDocument doc;
    ConfigStore::toJson(doc, !adminPass().isEmpty());
    doc["_backup"] = String("barobuddy ") + deviceId + " " + FW_VERSION;
    String s;
    serializeJsonPretty(doc, s);
    AsyncWebServerResponse* resp = r->beginResponse(200, "application/json", s);
    snprintf(disp, sizeof(disp), "attachment; filename=\"barobuddy-%s-settings.json\"", deviceId.c_str());
    resp->addHeader("Content-Disposition", disp);
    resp->addHeader("Cache-Control", "no-store");
    r->send(resp);
    return;
  }
  {
    Lock l(fsMutex);
    if (!LittleFS.exists(path)) {
      r->send(404, "application/json", "{\"ok\":false,\"error\":\"not found\"}");
      return;
    }
  }
  auto st = std::make_shared<FileState>();
  st->path = path;
  AsyncWebServerResponse* resp = r->beginChunkedResponse(
      "application/octet-stream", [st](uint8_t* out, size_t maxLen, size_t) -> size_t {
        Lock l(fsMutex);  // per chunk, so flushes and other requests aren't held up
        File f = LittleFS.open(st->path, "r");
        if (!f) return 0;
        size_t n = 0;
        if (f.seek(st->offset)) n = f.read(out, maxLen > 2048 ? 2048 : maxLen);
        f.close();
        st->offset += n;
        return n;
      });
  snprintf(disp, sizeof(disp), "attachment; filename=\"%s-%s\"", deviceId.c_str(), base.c_str());
  resp->addHeader("Content-Disposition", disp);
  resp->addHeader("Cache-Control", "no-store");
  r->send(resp);
}

// POST /api/file/delete?path=/h/<day>.bin. Only history day files: settings have factory reset.
void handleFileDelete(AsyncWebServerRequest* r) {
  if (!guard(r, true)) return;
  String path = r->hasParam("path") ? r->getParam("path")->value() : String();
  if (!safePath(path) || !path.startsWith("/h/") || !path.endsWith(".bin")) {
    r->send(400, "application/json", "{\"ok\":false,\"error\":\"only history files (/h/*.bin) can be deleted\"}");
    return;
  }
  bool ok;
  {
    Lock l(fsMutex);
    ok = LittleFS.remove(path);
  }
  r->send(ok ? 200 : 404, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"not found\"}");
}

void handleScan(AsyncWebServerRequest* r) {
  if (!guard(r, false)) return;
  // The scan itself runs in the main loop (Net); this only requests one and returns the cached list.
  if (r->hasParam("start")) Net::requestScan();
  JsonDocument d;
  Net::scanJson(d);
  sendJson(r, d);
}

void handleTest(AsyncWebServerRequest* r) {
  if (!guard(r, true)) return;
  AlertEvent ev{};
  ev.kind = AlertKind::Test;
  ev.priority = r->hasParam("urgent") ? 5 : 3;  // urgent: check the phone breaks through Do Not Disturb
  ev.dests = DEST_ALL;
  ev.windowMin = cfg.windowMin;
  ev.value = live.rateValid ? (float)live.rate : NAN;
  ev.pressure = live.pressure;
  ev.tempC = live.tempC;
  ev.humidity = live.humidity;
  ev.t = timeValid() ? nowEpoch() : 0;
  strlcpy(ev.rule, ev.priority >= 5 ? "Urgent test" : "Test", sizeof(ev.rule));
  Notify::dispatch(ev);
  sendOk(r);
}

// Simulation for testing rules: {"pressure":980,"rate":-2.5,"temp":1,"humidity":80,"minutes":30}
// (any subset; pressure = sea-level pressure for level rules), or {"off":true}.
void handleSim(AsyncWebServerRequest* r) {
  if (!guard(r, true)) return;
  JsonDocument d;
  const char* body = static_cast<const char*>(r->_tempObject);
  if (!body || deserializeJson(d, body)) {
    r->send(400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
    return;
  }
  if (d["off"] | false) {
    AlertEngine::simStop();
    sendOk(r);
    return;
  }
  auto val = [&](const char* k, float lo, float hi, bool& bad) {
    if (!d[k].is<float>()) return (float)NAN;
    float v = d[k];
    if (isnan(v) || v < lo || v > hi) bad = true;
    return v;
  };
  bool bad = false;
  float p = val("pressure", 300, 1100, bad), rate = val("rate", -50, 50, bad), t = val("temp", -40, 85, bad),
        h = val("humidity", 0, 100, bad);
  int minutes = d["minutes"] | 30;
  if (bad || minutes < 1 || minutes > 120 || (isnan(p) && isnan(rate) && isnan(t) && isnan(h))) {
    r->send(400, "application/json",
            "{\"ok\":false,\"error\":\"give pressure (300-1100), rate (-50..50), temp (-40..85) or humidity "
            "(0-100), and minutes 1-120\"}");
    return;
  }
  AlertEngine::simStart(p, rate, t, h, (uint16_t)minutes);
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

  // API docs: Swagger UI from a CDN (needs internet in the browser) over the embedded OpenAPI file
  server.on("/api/openapi.yaml", HTTP_GET, [](AsyncWebServerRequest* r) {
    AsyncWebServerResponse* resp =
        r->beginResponse(200, "application/yaml", OPENAPI_YAML_GZ, OPENAPI_YAML_GZ_LEN);
    resp->addHeader("Content-Encoding", "gzip");
    r->send(resp);
  });
  server.on("/api/docs", HTTP_GET, [](AsyncWebServerRequest* r) {
    r->send(200, "text/html", R"HTML(<!DOCTYPE html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>)HTML" PRODUCT_NAME R"HTML( API</title>
<link rel="stylesheet" href="https://unpkg.com/swagger-ui-dist@5/swagger-ui.css"></head><body>
<div id="ui"><p style="font-family:sans-serif;padding:20px">Loading Swagger UI from unpkg.com. Without internet
access, read the raw <a href="/api/openapi.yaml">openapi.yaml</a> instead.</p></div>
<script src="https://unpkg.com/swagger-ui-dist@5/swagger-ui-bundle.js"></script>
<script>window.onload=()=>SwaggerUIBundle({url:'/api/openapi.yaml',dom_id:'#ui',
 requestInterceptor:q=>{if(q.method&&q.method!='GET')q.headers['X-PM']='1';return q}});</script>
</body></html>)HTML");
  });

  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/history", HTTP_GET, handleHistory);
  server.on("/api/peers", HTTP_GET, [](AsyncWebServerRequest* r) {  // public, like /api/status
    JsonDocument d;
    Peers::json(d["units"].to<JsonArray>());
    sendJson(r, d);
  });
  server.on("/api/events", HTTP_GET, [](AsyncWebServerRequest* r) {  // public, like /api/status
    JsonDocument d;
    size_t limit = r->hasParam("limit") ? r->getParam("limit")->value().toInt() : 0;
    EventLog::json(d["events"].to<JsonArray>(), limit);
    sendJson(r, d);
  });
  server.on("/api/partitions", HTTP_GET, handlePartitions);
  server.on("/api/crash/dump", HTTP_GET, handleCrashDump);  // before /api/crash: routes match by prefix
  server.on("/api/crash/clear", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (!guard(r, true)) return;
    esp_core_dump_image_erase();
    sendOk(r);
  });
  server.on("/api/crash", HTTP_GET, handleCrash);
  server.on("/api/events/clear", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (!guard(r, true)) return;
    EventLog::clear();
    sendOk(r);
  });
  server.on("/api/export.csv", HTTP_GET, handleExport);
  server.on("/api/config", HTTP_GET, handleGetConfig);
  server.on("/api/config", HTTP_POST, handlePostConfig, nullptr, collectBody);
  server.on("/api/scan", HTTP_GET, handleScan);
  server.on("/api/files", HTTP_GET, handleFiles);
  server.on("/api/file", HTTP_GET, handleFile);
  server.on("/api/file/delete", HTTP_POST, handleFileDelete);
  server.on("/api/test", HTTP_POST, handleTest);
  server.on("/api/sim", HTTP_POST, handleSim, nullptr, collectBody);
  server.on("/api/geo", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (!guard(r, true)) return;
    Geo::requestLookup();
    sendOk(r);
  });

  server.on("/api/update/check", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (!guard(r, true)) return;
    FwUpdate::requestCheck();
    sendOk(r);
  });
  server.on("/api/update/install", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (!guard(r, true)) return;
    String err;
    if (Update.isRunning()) err = "a firmware upload is in progress";
    else if (!FwUpdate::requestInstall(err)) {}
    if (err.length()) {
      JsonDocument d;
      d["ok"] = false;
      d["error"] = err;
      sendJson(r, d, 409);
      return;
    }
    sendOk(r);
  });

  server.on("/api/reboot", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (!guard(r, true)) return;
    g_requestReboot = true;
    sendOk(r);
  });

  server.on("/api/clear-history", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (!guard(r, true)) return;
    History::clearAll();
    sendOk(r);
  });

  server.on("/api/factory-reset", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (!guard(r, true)) return;
    History::clearAll();  // a factory reset erases everything the unit has stored
    EventLog::clear();
    Geo::forget();
    ConfigStore::factoryReset();
    g_requestReboot = true;
    sendOk(r);
  });

  // Firmware update: POST multipart with the .bin file
  server.on(
      "/update", HTTP_POST,
      [](AsyncWebServerRequest* r) {
        if (uploadForbidden) {
          r->send(403, "application/json", "{\"ok\":false,\"error\":\"forbidden\"}");
          return;
        }
        if (!uploadAuthorized) {
          if (uint32_t s = lockedFor(r)) sendLocked(r, s);
          else r->requestAuthentication();
          return;
        }
        if (uploadBusy) {
          r->send(409, "application/json", "{\"ok\":false,\"error\":\"an update from GitHub is installing\"}");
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
          uploadForbidden = !hostAllowed(r) || !r->hasHeader("X-PM");  // see guard()
          String pass = adminPass();
          uploadAuthorized = !uploadForbidden && (pass.isEmpty() || (!lockedFor(r) && passwordOk(r, pass)));
          if (!uploadAuthorized) return;
          uploadBusy = FwUpdate::installing();
          if (uploadBusy) return;
          if (Update.isRunning()) {
            Update.abort();  // an earlier upload was cut off; start over
            Serial.println("[ota] aborted an unfinished update");
          }
          r->onDisconnect([]() {
            if (Update.isRunning() && !Update.isFinished()) {
              Update.abort();
              Serial.println("[ota] upload interrupted, aborted");
            }
          });
          Serial.printf("[ota] receiving %s\n", filename.c_str());
          uploadWrongChip = !imageMatchesChip(data, len);
          if (uploadWrongChip) {
            Serial.println("[ota] rejected: image is for a different chip (expected " FW_ENV ")");
            return;
          }
          if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) Update.printError(Serial);
        }
        if (!uploadAuthorized || uploadBusy || uploadWrongChip) return;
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
