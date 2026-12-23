// Barometric Buddy: ESP32 / ESP32-S3 barometric pressure monitor
// - Samples a BME280, AHT20 + BMP280 or BMP280 every 10 s, stores 1-minute averages
// - Computes pressure rate (mbar/hr) on-device; configurable alert rules (rate and level)
// - Web dashboard + settings, setup portal, OTA updates
// - History on internal flash (LittleFS)
// - Notifications: ntfy, Home Assistant (MQTT), Discord, generic webhook

#include <Arduino.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <WiFi.h>
#include <nvs.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <time.h>

#include <vector>

#include "AlertEngine.h"
#include "Calc.h"
#include "Config.h"
#include "EventLog.h"
#include "FwUpdate.h"
#include "Geo.h"
#include "History.h"
#include "Led.h"
#include "Improv.h"
#include "MqttHA.h"
#include "Net.h"
#include "Notify.h"
#include "Peers.h"
#include "Sensors.h"
#include "Shared.h"
#include "WebUI.h"

SemaphoreHandle_t fsMutex = nullptr;
SemaphoreHandle_t tlsMutex = nullptr;
SemaphoreHandle_t cfgMutex = nullptr;
LiveData live;
volatile bool g_requestReboot = false;
volatile bool g_requestReconfigure = false;
volatile uint32_t g_otaLastMs = 0;

bool timeValid() { return time(nullptr) > 1700000000; }
uint32_t nowEpoch() { return (uint32_t)time(nullptr); }

String formatLocalTime(uint32_t epoch) {
  if (epoch < 1700000000) return "--";
  time_t t = epoch;
  struct tm tmv;
  localtime_r(&t, &tmv);
  char buf[32];
  strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tmv);
  return buf;
}

namespace {
// 1-minute accumulator
double accP = 0, accT = 0, accH = 0;
uint16_t nP = 0, nT = 0, nH = 0;
uint32_t currentMinute = 0;

bool historyLoaded = false;
uint32_t lastSampleMs = 0;
uint32_t lastFlushMs = 0;
uint32_t lastPruneDay = 0;
uint32_t bootBtnDownMs = 0;

float seaLevelFrom(float p, float altM) { return Calc::seaLevel(p, altM); }

void sample() {
  float p, t, h;
  bool ok = Sensors::read(p, t, h);
  float tOff, hOff, pOff, alt;
  {
    // floats: no lock needed for a consistent-enough read
    tOff = cfg.tempOffset;
    hOff = cfg.humOffset;
    pOff = cfg.pressOffset;
    alt = cfg.altitudeM;
  }
  if (!isnan(p)) p += pOff;
  if (!isnan(t)) t += tOff;
  if (!isnan(h)) h = constrain(h + hOff, 0.0f, 100.0f);

  live.sensorOk = ok;
  live.pressure = p;
  live.seaLevel = seaLevelFrom(p, alt);
  live.tempC = t;
  live.humidity = h;
  live.lastReadMs = millis();

  if (!isnan(p)) { accP += p; nP++; }
  if (!isnan(t)) { accT += t; nT++; }
  if (!isnan(h)) { accH += h; nH++; }
}

// Close the current 1-minute average. Returns false if there were no pressure readings.
bool takeMinute(HistRec& r, uint32_t t) {
  bool ok = nP > 0;
  if (ok) {
    r.t = t;
    r.p = accP / nP;
    r.tc = nT ? accT / nT : NAN;
    r.rh = nH ? accH / nH : NAN;
  }
  accP = accT = accH = 0;
  nP = nT = nH = 0;
  return ok;
}

// ---- Before the clock is set (e.g. power back but no internet) ----
// Minutes are kept against uptime and converted to real times once NTP syncs, so a power cut
// during an internet outage doesn't leave a gap in the history.
std::vector<HistRec> preSync;   // r.t = uptime seconds
uint32_t preMinute = 0;         // uptime minute being accumulated

void finishPreSyncMinute() {
  HistRec r;
  if (!takeMinute(r, preMinute * 60 + 30)) return;
  size_t cap = psramFound() ? 1440 : 360;  // 24 h / 6 h
  if (preSync.size() >= cap) preSync.erase(preSync.begin());
  preSync.push_back(r);
}

void backfillPreSync(uint32_t now) {
  if (preSync.empty()) return;
  uint32_t bootEpoch = now - millis() / 1000;
  for (HistRec& r : preSync) {
    r.t += bootEpoch;
    History::add(r);  // ignores anything not newer than what's already stored
  }
  Serial.printf("[main] backfilled %u minutes recorded before the clock was set\n", (unsigned)preSync.size());
  preSync.clear();
  preSync.shrink_to_fit();
}

void finishMinute(uint32_t minute) {
  HistRec r;
  if (!takeMinute(r, minute * 60 + 30)) return;

  History::add(r);

  uint32_t now = nowEpoch();
  float rate = 0;
  bool valid = History::computeRate(now, cfg.windowMin, rate);
  live.rateValid = valid;
  if (valid) live.rate = rate;

  AlertEngine::evaluate(now, r.p, seaLevelFrom(r.p, cfg.altitudeM), r.tc, r.rh);
  MqttHA::publishState();
}

// ---- System messages to ntfy: startup / firmware update, warm-up done, sensor lost / back ----
String prevFw;                 // firmware version of the previous boot (NVS), "" if unknown
bool startupSent = false, warmupSent = false, sensorLostSent = false;
uint32_t sensorBadSince = 0;
uint32_t wifiUpMs = 0;

const char* resetReason(bool& abnormal) {
  abnormal = false;
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power on or reset button";  // the S3's EN pin reports as power-on
    case ESP_RST_SW: return "restart (settings, update or reboot button)";
    case ESP_RST_EXT: return "reset button";
    case ESP_RST_DEEPSLEEP: return "wake from sleep";
    case ESP_RST_BROWNOUT: abnormal = true; return "brownout (supply voltage dipped)";
    case ESP_RST_PANIC: abnormal = true; return "crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: abnormal = true; return "watchdog (firmware hung)";
    default: return "other";
  }
}

void rememberFirmware() {
  Preferences p;
  if (!p.begin("pm", false)) return;
  prevFw = p.getString("fw", "");
  if (prevFw != FW_VERSION) p.putString("fw", FW_VERSION);
  p.end();
}

// Settings handed over by the previous firmware for a remote switch (the ESPHome "Switch to Barometric
// Buddy" button, docs/migrate-from-esphome.md): NVS namespace "bbseed", strings ssid, pass, and optionally
// mqtt_host, mqtt_port, mqtt_user, mqtt_pass (turns the Home Assistant connection on). Used only by a
// unit with no Wi-Fi saved; erased either way.
String handoverStr(nvs_handle_t h, const char* key) {
  size_t n = 0;
  if (nvs_get_str(h, key, nullptr, &n) != ESP_OK || n < 2 || n > 128) return "";
  std::vector<char> b(n);
  if (nvs_get_str(h, key, b.data(), &n) != ESP_OK) return "";
  return String(b.data());
}

void adoptHandover() {
  nvs_handle_t h;
  if (nvs_open("bbseed", NVS_READONLY, &h) != ESP_OK) return;  // nothing handed over
  String ssid = handoverStr(h, "ssid"), pass = handoverStr(h, "pass");
  String mHost = handoverStr(h, "mqtt_host"), mPort = handoverStr(h, "mqtt_port");
  String mUser = handoverStr(h, "mqtt_user"), mPass = handoverStr(h, "mqtt_pass");
  nvs_close(h);
  bool fresh;
  {
    Lock l(cfgMutex);
    fresh = cfg.wifiSsid.isEmpty();
    if (fresh && ssid.length()) {
      cfg.wifiSsid = ssid;
      cfg.wifiPass = pass;
      if (mHost.length()) {
        cfg.mqttEnabled = true;
        cfg.mqttHost = mHost;
        if (mPort.toInt() > 0 && mPort.toInt() < 65536) cfg.mqttPort = mPort.toInt();
        cfg.mqttUser = mUser;
        cfg.mqttPass = mPass;
      }
    }
  }
  if (fresh && ssid.length()) {
    bool ok = ConfigStore::save();
    Serial.printf("[main] took over Wi-Fi '%s'%s from the previous firmware (%s)\n", ssid.c_str(),
                  mHost.length() ? " and MQTT" : "", ok ? "saved" : "SAVE FAILED");
  } else {
    Serial.println("[main] handed-over settings ignored: Wi-Fi is already set up");
  }
  if (nvs_open("bbseed", NVS_READWRITE, &h) == ESP_OK) {
    nvs_erase_all(h);
    nvs_commit(h);
    nvs_close(h);
  }
}

// After an update from a firmware whose bootloader has rollback on (ESPHome's has), the new image runs
// on trial and the bootloader reverts on the next reset unless the image confirms itself. Confirm once
// the unit is on Wi-Fi a minute after boot; if it never gets there, a power cycle brings the old one back.
void confirmFirmware() {
  static bool done = false;
  if (done || millis() < 60000 || !Net::ready()) return;
  done = true;
  esp_ota_img_states_t st;
  if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK &&
      st == ESP_OTA_IMG_PENDING_VERIFY) {
    esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
    Serial.printf("[main] firmware confirmed after update (%s)\n", e == ESP_OK ? "ok" : esp_err_to_name(e));
  }
}

void systemMessages() {
  // "Started": wait for the clock (so the message and status carry the time), at most 30 s
  if (!startupSent && Net::staConnected() && !wifiUpMs) wifiUpMs = millis();
  if (!startupSent && wifiUpMs && Net::staConnected() && (timeValid() || millis() - wifiUpMs > 30000)) {
    startupSent = true;
    bool abnormal;
    const char* why = resetReason(abnormal);
    bool updated = prevFw.length() && prevFw != FW_VERSION;
    String txt;
    if (updated) txt = "Firmware updated to " FW_VERSION " (was " + prevFw + "). ";
    else txt = "Firmware " FW_VERSION ". ";
    txt += "Restart: " + String(why) + ". ";
    if (!cfg.hideNet) txt += "IP " + WiFi.localIP().toString() + ", Wi-Fi " + String(WiFi.RSSI()) + " dBm. ";
    txt += "Sensor: " + Sensors::describe() + ".";
    if (abnormal && why[0] != 'b') txt += " Crash report: System tab, or /api/crash on the unit.";
    Notify::system(updated ? "Firmware updated" : "Started", txt, abnormal ? 4 : 2,
                   abnormal ? "warning" : (updated ? "package" : "arrows_counterclockwise"));
  }

  if (startupSent && !warmupSent && live.rateValid) {
    warmupSent = true;
    char buf[160];
    snprintf(buf, sizeof(buf),
             "Rate available %lu min after start (%u-min window). Now %.1f mbar, %+.2f mbar/hr. Alerts are armed.",
             (unsigned long)(millis() / 60000), (unsigned)cfg.windowMin, (float)live.pressure,
             (float)live.rate);
    Notify::system("Monitoring active", buf, 2, "white_check_mark");
  }

  if (!live.lastReadMs) return;  // no read attempted yet
  if (!live.sensorOk) {
    if (!sensorBadSince) sensorBadSince = millis();
    if (startupSent && !sensorLostSent && millis() - sensorBadSince > 120000) {
      sensorLostSent = true;
      String w = Sensors::warning();
      Notify::system("Sensor problem",
                     "No pressure readings for 2 min" + (w.length() ? " (" + w + ")" : String("")) +
                         ". Alerts are paused until it's back. Check the wiring (SDA " +
                         String(PIN_I2C_SDA) + ", SCL " + String(PIN_I2C_SCL) + ", 3V3).",
                     4, "warning");
    }
  } else {
    sensorBadSince = 0;
    if (sensorLostSent) {
      sensorLostSent = false;
      Notify::system("Sensor back", "Readings resumed: " + Sensors::describe() + ".", 3,
                     "white_check_mark");
    }
  }
}

// ---- Daily summary at cfg.summaryHour (local time) ----
int lastSummaryYday = -1;

void dailySummary(uint32_t now) {
  if (!cfg.summaryOn) return;
  time_t t = now;
  struct tm lt;
  localtime_r(&t, &lt);
  if (lt.tm_hour != cfg.summaryHour || lt.tm_yday == lastSummaryYday) return;
  lastSummaryYday = lt.tm_yday;
  History::Stats s = History::stats(now - 86400, now);
  if (s.n < 60 || isnan(s.pMin)) return;  // less than an hour of data: nothing worth summarising
  auto hm = [](uint32_t e) {
    time_t x = e;
    struct tm m;
    localtime_r(&x, &m);
    char b[8];
    strftime(b, sizeof(b), "%H:%M", &m);
    return String(b);
  };
  auto f = [](float c) { return c * 9.0f / 5.0f + 32.0f; };
  String txt = "Last 24 h: pressure " + String(s.pMin, 1) + " (" + hm(s.pMinT) + ") to " + String(s.pMax, 1) +
               " mbar (" + hm(s.pMaxT) + "), now " + String(live.pressure, 1) + ".";
  float r3;
  if (History::computeRate(now, 180, r3)) {
    float d = r3 * 3;
    txt += " 3 h: " + String(Calc::tendency(d));
    if (fabsf(d) >= 0.1f) txt += String(" (") + (d > 0 ? "+" : "-") + String(fabsf(d), 1) + " mbar)";
    txt += ".";
  }
  if (!isnan(s.tMin)) {
    char b[80];
    snprintf(b, sizeof(b), " Temp %.1f to %.1f \xC2\xB0" "C (%.0f to %.0f \xC2\xB0" "F).", s.tMin, s.tMax, f(s.tMin), f(s.tMax));
    txt += b;
  }
  if (!isnan(s.hMin)) txt += " Humidity " + String(s.hMin, 0) + " to " + String(s.hMax, 0) + " %.";
  if (live.rateValid) txt += " Alerts: " + AlertEngine::activeNames() + ".";
  Notify::summary(txt);
}

void checkBootButton() {
  if (digitalRead(PIN_BOOT_BTN) == LOW) {
    if (!bootBtnDownMs) bootBtnDownMs = millis();
    if (millis() - bootBtnDownMs > 6000) {
      Serial.println("[main] BOOT held 6 s: factory reset");
      History::clearAll();
      Geo::forget();
      ConfigStore::factoryReset();
      delay(200);
      ESP.restart();
    }
  } else {
    bootBtnDownMs = 0;
  }
}
}  // namespace

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.printf("\n[main] " PRODUCT_NAME " %s (%s, SDA=%d SCL=%d)\n", FW_VERSION, FW_ENV, PIN_I2C_SDA,
                PIN_I2C_SCL);

  fsMutex = xSemaphoreCreateMutex();
  cfgMutex = xSemaphoreCreateMutex();
  tlsMutex = xSemaphoreCreateMutex();
  pinMode(PIN_BOOT_BTN, INPUT_PULLUP);

  if (!LittleFS.begin(true)) Serial.println("[main] LittleFS mount failed");
  rememberFirmware();

  ConfigStore::begin();
  adoptHandover();
  Led::begin();
  Sensors::begin(PIN_I2C_SDA, PIN_I2C_SCL, cfg.sensorType);
  History::begin();
  AlertEngine::begin();
  EventLog::begin();
  Notify::begin();
  MqttHA::begin();
  Net::begin();
  Geo::begin();
  FwUpdate::begin();
  Peers::begin();
  WebUI::begin();

  sample();
  lastSampleMs = millis();
  lastFlushMs = millis();

  // Watchdog on the main loop too: a hung network call reboots the unit instead of leaving it dead.
  // 30 s leaves room for the blocking MQTT connect (5 s) and history flushes. The same timeout
  // applies to the other watched tasks (AsyncTCP).
  esp_task_wdt_config_t wdt = {};
  wdt.timeout_ms = 30000;
  wdt.idle_core_mask = 0;
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0
  wdt.idle_core_mask |= 1;
#endif
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1 && !CONFIG_FREERTOS_UNICORE
  wdt.idle_core_mask |= 2;
#endif
  wdt.trigger_panic = true;
  esp_task_wdt_reconfigure(&wdt);
  enableLoopWDT();  // the Arduino core feeds it after each loop()
}

void loop() {
  Net::loop();
  Improv::loop();
  MqttHA::loop();
  Geo::loop();
  FwUpdate::loop();
  Peers::loop();
  AlertEngine::loop();
  checkBootButton();
  confirmFirmware();
  systemMessages();

  if (millis() - lastSampleMs >= SAMPLE_INTERVAL_MS) {
    lastSampleMs = millis();
    sample();
  }

  if (timeValid()) {
    uint32_t now = nowEpoch();

    if (!historyLoaded) {
      History::loadRecent(now);
      History::prune(now, cfg.retentionDays);
      lastPruneDay = now / 86400;
      backfillPreSync(now);
      currentMinute = now / 60;
      historyLoaded = true;
      Serial.printf("[main] clock synced: %s\n", formatLocalTime(now).c_str());
    }

    uint32_t minute = now / 60;
    if (minute != currentMinute) {
      finishMinute(currentMinute);
      currentMinute = minute;
    }

    if (millis() - lastFlushMs >= (uint32_t)cfg.flushMin * 60000UL) {
      lastFlushMs = millis();
      // a small file system fills up before the daily prune: make room, then write what's still pending
      bool ok = History::flush();
      if (!ok || History::nearlyFull()) {
        History::prune(now, cfg.retentionDays);
        if (!ok) History::flush();
      }
    }

    dailySummary(now);

    if (now / 86400 != lastPruneDay) {
      lastPruneDay = now / 86400;
      History::prune(now, cfg.retentionDays);
    }
  } else if (!historyLoaded) {
    uint32_t m = millis() / 60000;
    if (m != preMinute) {
      finishPreSyncMinute();
      preMinute = m;
    }
  }

  if (g_requestReconfigure) {
    g_requestReconfigure = false;
    Net::applyTimezone();
    MqttHA::reconfigure();
    // re-evaluate with new thresholds on the next minute
  }

  if (g_requestReboot) {
    Serial.println("[main] rebooting");
    History::flush();
    delay(800);  // let the HTTP response go out
    ESP.restart();
  }

  delay(5);
}
