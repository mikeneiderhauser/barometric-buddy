#pragma once
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

// ---- Board (set per environment in platformio.ini) ----
#ifndef BOARD_MODEL
#define BOARD_MODEL "ESP32-S3"
#endif
#ifndef FW_ENV
#define FW_ENV "esp32s3-n16r8"
#endif
#ifndef I2C_SDA_PIN
#define I2C_SDA_PIN 8
#endif
#ifndef I2C_SCL_PIN
#define I2C_SCL_PIN 9
#endif
// Setup network (AP) WPA2 password for new / factory-reset units (8-63 chars). Override per machine in
// platformio_local.ini ([local] build_flags) to use your own.
#ifndef DEFAULT_AP_PASS
#define DEFAULT_AP_PASS "barobuddy"
#endif
// GitHub repository the update check reads releases from (owner/name)
#ifndef UPDATE_REPO
#define UPDATE_REPO "mikeneiderhauser/barometric-buddy"
#endif
// Product name (UI, setup network, default device name, MQTT / Home Assistant ids)
#define PRODUCT_NAME "Barometric Buddy"
#define MQTT_PREFIX "barobuddy"     // topics barobuddy/<id>/..., HA ids barobuddy_<id>_...
#define OLD_MQTT_PREFIX "pressuremon"  // before the rename: its retained topics are cleared on connect
#define AP_PREFIX "BarometricBuddy-"  // setup network SSID: BarometricBuddy-<id>
#define HOST_PREFIX "barobuddy-"      // mDNS / DHCP hostname: barobuddy-<id>.local
#define ONBOARD_HOST "barobuddy"      // extra mDNS name (barobuddy.local) until the unit is set up
// Onboard status LED: S3 devkits/clones have a WS2812 RGB LED on GPIO 48 (some boards need the "RGB"
// solder bridge closed); classic ESP32 devkits have a single-colour LED on GPIO 2.
#ifndef LED_PIN_DEFAULT
#define LED_PIN_DEFAULT 48
#endif
#ifndef LED_RGB_DEFAULT
#define LED_RGB_DEFAULT 1
#endif

// ---- Pins ----
static constexpr int PIN_I2C_SDA = I2C_SDA_PIN;
static constexpr int PIN_I2C_SCL = I2C_SCL_PIN;
static constexpr int PIN_BOOT_BTN = 0;   // hold 6 s at runtime = factory reset (BOOT on every devkit)

// ---- Timing ----
static constexpr uint32_t SAMPLE_INTERVAL_MS = 10000;      // sensor read

// ---- Locks ----
extern SemaphoreHandle_t fsMutex;   // LittleFS access
extern SemaphoreHandle_t cfgMutex;  // cfg String fields
// One TLS connection at a time (FwUpdate, Geo, Notify): each needs ~40 KB of heap, which a board without
// PSRAM can't spare twice. Outermost lock: take it before fs / cfg, never while holding them.
extern SemaphoreHandle_t tlsMutex;

class Lock {
 public:
  explicit Lock(SemaphoreHandle_t m) : m_(m) { xSemaphoreTake(m_, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(m_); }
  Lock(const Lock&) = delete;
  Lock& operator=(const Lock&) = delete;

 private:
  SemaphoreHandle_t m_;
};

// ---- Latest values (written by main loop, read by web/MQTT) ----
struct LiveData {
  volatile bool sensorOk = false;
  volatile float pressure = NAN;   // station pressure, mbar (== hPa)
  volatile float seaLevel = NAN;   // altitude-corrected, mbar
  volatile float tempC = NAN;
  volatile float humidity = NAN;
  volatile bool rateValid = false;
  volatile float rate = 0;         // mbar per hour (+ rising, - falling)
  volatile uint32_t lastReadMs = 0;
};
extern LiveData live;

extern volatile bool g_requestReboot;
extern volatile uint32_t g_otaLastMs;  // millis() of the last OTA chunk received (0 = none)
extern volatile bool g_requestReconfigure;

bool timeValid();
uint32_t nowEpoch();
String formatLocalTime(uint32_t epoch);
