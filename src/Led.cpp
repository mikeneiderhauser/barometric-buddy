#include "Led.h"

#include <math.h>
#include <time.h>

#include "AlertEngine.h"
#include "Config.h"
#include "Net.h"
#include "Shared.h"

namespace {

enum class State : uint8_t { Off, Ota, Alert, Fault, Near, Setup, Connecting, Normal };

int pin = -1;
bool rgb = true;
volatile State shown = State::Off;
volatile int8_t shownDir = 0;
uint8_t lastR = 1, lastG = 1, lastB = 1;  // force the first write

struct Settings {
  uint8_t mode = 2, bright = 20, nearPct = 75, qs = 0, qe = 0;
  bool beat = false, quietAlerts = true;
};

Settings readSettings() {
  Settings s;
  Lock l(cfgMutex);
  s.mode = cfg.ledMode;
  s.bright = cfg.ledBright;
  s.nearPct = cfg.ledNear;
  s.qs = cfg.ledQuietStart;
  s.qe = cfg.ledQuietEnd;
  s.beat = cfg.ledBeat;
  s.quietAlerts = cfg.ledQuietAlerts;
  return s;
}

bool inQuietHours(const Settings& s) {
  if (s.qs == s.qe || !timeValid()) return false;
  time_t t = time(nullptr);
  struct tm tmv;
  localtime_r(&t, &tmv);
  int h = tmv.tm_hour;
  return s.qs < s.qe ? (h >= s.qs && h < s.qe) : (h >= s.qs || h < s.qe);  // may wrap midnight
}

// Highest-priority state that the settings allow.
State pick(const Settings& s, int8_t& dir) {
  dir = 0;
  if (s.mode == 0) return State::Off;
  bool alerts = s.mode >= 2;
  bool quiet = inQuietHours(s);

  if (g_otaLastMs && millis() - g_otaLastMs < 3000) return State::Ota;
  int8_t ad = AlertEngine::ledActiveDir();
  if (alerts && ad != 0 && (!quiet || s.quietAlerts)) {
    dir = ad;
    return State::Alert;
  }
  if (quiet) return State::Off;
  if (!live.sensorOk && millis() > 15000) return State::Fault;
  if (alerts && s.nearPct && AlertEngine::ledNear()) return State::Near;
  if (Net::apActive()) return State::Setup;
  if (!Net::staConnected() || !timeValid()) return State::Connecting;
  return State::Normal;
}

// 0..1 smooth "breathing" wave with the given period
float breathe(uint32_t t, uint32_t periodMs) {
  float x = (float)(t % periodMs) / periodMs;
  float v = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * x);
  return v * v;  // rough gamma so the dim end lasts longer
}

bool blink(uint32_t t, uint32_t onMs, uint32_t periodMs) { return t % periodMs < onMs; }

void write(uint8_t r, uint8_t g, uint8_t b) {
  if (r == lastR && g == lastG && b == lastB) return;
  lastR = r;
  lastG = g;
  lastB = b;
  if (rgb) {
    rgbLedWrite(pin, r, g, b);
  } else {
    uint8_t v = r > g ? (r > b ? r : b) : (g > b ? g : b);
    ledcWrite(pin, v);
  }
}

void render(State st, int8_t dir, uint8_t brightPct, bool beat) {
  uint32_t t = millis();
  float level = 0;
  uint8_t r = 0, g = 0, b = 0;
  switch (st) {
    case State::Off: break;
    case State::Ota:  // white, fast flicker
      r = g = b = 255;
      level = blink(t, 100, 200) ? 1 : 0;
      break;
    case State::Alert:  // red: slow pulse when falling, double blink when rising / above
      r = 255;
      if (dir < 0) level = 0.1f + 0.9f * breathe(t, 2000);
      else level = (blink(t, 120, 1500) || (t % 1500 >= 280 && t % 1500 < 400)) ? 1 : 0;
      break;
    case State::Fault:  // purple, one blink a second: sensor not responding
      r = 160;
      b = 255;
      level = blink(t, 150, 1000) ? 1 : 0;
      break;
    case State::Near:  // amber, slow pulse
      r = 255;
      g = 110;
      level = 0.05f + 0.95f * breathe(t, 4000);
      break;
    case State::Setup:  // blue, 1 s on / 1 s off
      b = 255;
      level = blink(t, 1000, 2000) ? 1 : 0;
      break;
    case State::Connecting:  // cyan, short blink
      g = 200;
      b = 255;
      level = blink(t, 200, 1000) ? 1 : 0;
      break;
    case State::Normal:  // optional dim green heartbeat every 5 s
      g = 255;
      level = beat && blink(t, 60, 5000) ? 0.5f : 0;
      break;
  }
  float k = level * brightPct / 100.0f;
  auto scale = [&](uint8_t c) -> uint8_t {
    if (!c || k <= 0) return 0;
    int v = (int)lroundf(c * k);
    return v < 1 ? 1 : (v > 255 ? 255 : v);
  };
  write(scale(r), scale(g), scale(b));
}

void task(void*) {
  Settings s = readSettings();
  uint32_t lastCfg = millis();
  for (;;) {
    if (millis() - lastCfg > 1000) {
      lastCfg = millis();
      s = readSettings();
    }
    int8_t dir = 0;
    State st = pick(s, dir);
    shown = st;
    shownDir = dir;
    render(st, dir, s.bright, s.beat);
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

}  // namespace

namespace Led {

bool pinAllowed(int p) {
  if (p == -1) return true;
  if (p < 0 || p == PIN_I2C_SDA || p == PIN_I2C_SCL || p == PIN_BOOT_BTN) return false;
#if CONFIG_IDF_TARGET_ESP32S3
  // 1-18, 21, 38-42, 47, 48. Not: 0/3/45/46 strapping, 19/20 USB, 26-32 flash,
  // 33-37 octal PSRAM, 43/44 UART0 (serial logs).
  return (p >= 1 && p <= 18 && p != 3) || p == 21 || (p >= 38 && p <= 42) || p == 47 || p == 48;
#else
  // Classic ESP32 outputs. Not: 1/3 UART0, 6-11 flash, 12/15 strapping, 34-39 input only.
  static const int8_t ok[] = {2, 4, 5, 13, 14, 16, 17, 18, 19, 21, 22, 23, 25, 26, 27, 32, 33};
  for (int8_t q : ok)
    if (q == p) return true;
  return false;
#endif
}

void begin() {
  {
    Lock l(cfgMutex);
    pin = cfg.ledPin;
    rgb = cfg.ledRgb;
  }
  if (pin < 0 || !pinAllowed(pin)) {
    Serial.println("[led] no status LED configured");
    return;
  }
  if (!rgb) ledcAttach(pin, 5000, 8);
  write(0, 0, 0);
  xTaskCreatePinnedToCore(task, "led", 3072, nullptr, 1, nullptr, 1);
  Serial.printf("[led] %s LED on GPIO %d\n", rgb ? "RGB" : "single-colour", pin);
}

const char* stateName() {
  if (pin < 0) return "no LED";
  switch (shown) {
    case State::Off: return "off";
    case State::Ota: return "firmware update";
    case State::Alert: return shownDir < 0 ? "alert (falling / below)" : "alert (rising / above)";
    case State::Fault: return "sensor fault";
    case State::Near: return "approaching an alert";
    case State::Setup: return "setup AP";
    case State::Connecting: return "connecting";
    case State::Normal: return "normal";
  }
  return "?";
}

}  // namespace Led
