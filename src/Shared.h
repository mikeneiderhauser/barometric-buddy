#pragma once
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

// ---- Pins ----
static constexpr int PIN_I2C_SDA = 8;
static constexpr int PIN_I2C_SCL = 9;
static constexpr int PIN_BOOT_BTN = 0;   // hold 6 s at runtime = factory reset

// ---- Timing ----
static constexpr uint32_t SAMPLE_INTERVAL_MS = 10000;      // sensor read
static constexpr uint32_t FLUSH_INTERVAL_MS = 10UL * 60UL * 1000UL;  // history -> flash

// ---- Locks ----
extern SemaphoreHandle_t fsMutex;   // LittleFS access
extern SemaphoreHandle_t cfgMutex;  // cfg String fields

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
extern volatile bool g_requestReconfigure;

bool timeValid();
uint32_t nowEpoch();
String formatLocalTime(uint32_t epoch);
