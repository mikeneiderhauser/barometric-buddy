// ESP32 / ESP32-S3 barometric pressure monitor
// - Samples AHT20 + BMP280 every 10 s, stores 1-minute averages
// - Computes pressure rate (mbar/hr) on-device; configurable alert rules (rate and level)
// - Web dashboard + settings, setup portal, OTA updates
// - History on internal flash (LittleFS)
// - Notifications: ntfy, Home Assistant (MQTT), Discord, generic webhook

#include <Arduino.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_system.h>
#include <time.h>

#include "AlertEngine.h"
#include "Config.h"
#include "History.h"
#include "Led.h"
#include "MqttHA.h"
#include "Net.h"
#include "Notify.h"
#include "Sensors.h"
#include "Shared.h"
#include "WebUI.h"

SemaphoreHandle_t fsMutex = nullptr;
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

float seaLevelFrom(float p, float altM) {
  if (isnan(p) || altM == 0) return p;
  return p / powf(1.0f - altM / 44330.0f, 5.255f);
}

void sample() {
  float p, t, h;
  bool ok = Sensors::read(p, t, h);
  float tOff, hOff, alt;
  {
    // floats: no lock needed for a consistent-enough read
    tOff = cfg.tempOffset;
    hOff = cfg.humOffset;
    alt = cfg.altitudeM;
  }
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

void finishMinute(uint32_t minute) {
  if (nP == 0) {
    accP = accT = accH = 0;
    nP = nT = nH = 0;
    return;
  }
  HistRec r;
  r.t = minute * 60 + 30;
  r.p = accP / nP;
  r.tc = nT ? accT / nT : NAN;
  r.rh = nH ? accH / nH : NAN;
  accP = accT = accH = 0;
  nP = nT = nH = 0;

  History::add(r);

  uint32_t now = nowEpoch();
  float rate = 0;
  bool valid = History::computeRate(now, cfg.windowMin, rate);
  live.rateValid = valid;
  if (valid) live.rate = rate;

  AlertEngine::evaluate(now, r.p, seaLevelFrom(r.p, cfg.altitudeM));
  MqttHA::publishState();
}

// ---- System messages to ntfy: startup / firmware update, warm-up done, sensor lost / back ----
String prevFw;                 // firmware version of the previous boot (NVS), "" if unknown
bool startupSent = false, warmupSent = false, sensorLostSent = false;
uint32_t sensorBadSince = 0;

const char* resetReason(bool& abnormal) {
  abnormal = false;
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power on";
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

void systemMessages() {
  if (!startupSent && Net::staConnected()) {
    startupSent = true;
    bool abnormal;
    const char* why = resetReason(abnormal);
    bool updated = prevFw.length() && prevFw != FW_VERSION;
    String txt;
    if (updated) txt = "Firmware updated to " FW_VERSION " (was " + prevFw + "). ";
    else txt = "Firmware " FW_VERSION ". ";
    txt += "Restart: " + String(why) + ". IP " + WiFi.localIP().toString() + ", Wi-Fi " +
           String(WiFi.RSSI()) + " dBm. Sensor: " + Sensors::describe() + ".";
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

void checkBootButton() {
  if (digitalRead(PIN_BOOT_BTN) == LOW) {
    if (!bootBtnDownMs) bootBtnDownMs = millis();
    if (millis() - bootBtnDownMs > 6000) {
      Serial.println("[main] BOOT held 6 s: factory reset");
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
  Serial.printf("\n[main] Pressure Monitor %s (%s, SDA=%d SCL=%d)\n", FW_VERSION, FW_ENV, PIN_I2C_SDA,
                PIN_I2C_SCL);

  fsMutex = xSemaphoreCreateMutex();
  cfgMutex = xSemaphoreCreateMutex();
  pinMode(PIN_BOOT_BTN, INPUT_PULLUP);

  if (!LittleFS.begin(true)) Serial.println("[main] LittleFS mount failed");
  rememberFirmware();

  ConfigStore::begin();
  Led::begin();
  Sensors::begin(PIN_I2C_SDA, PIN_I2C_SCL, cfg.sensorType);
  History::begin();
  AlertEngine::begin();
  Notify::begin();
  MqttHA::begin();
  Net::begin();
  WebUI::begin();

  sample();
  lastSampleMs = millis();
  lastFlushMs = millis();
}

void loop() {
  Net::loop();
  MqttHA::loop();
  checkBootButton();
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
      currentMinute = now / 60;
      historyLoaded = true;
      Serial.printf("[main] clock synced: %s\n", formatLocalTime(now).c_str());
    }

    uint32_t minute = now / 60;
    if (minute != currentMinute) {
      finishMinute(currentMinute);
      currentMinute = minute;
    }

    if (millis() - lastFlushMs >= FLUSH_INTERVAL_MS) {
      lastFlushMs = millis();
      History::flush();
    }

    if (now / 86400 != lastPruneDay) {
      lastPruneDay = now / 86400;
      History::prune(now, cfg.retentionDays);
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
