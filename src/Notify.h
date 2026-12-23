#pragma once
#include <Arduino.h>

// System: device messages (startup, warm-up, sensor problems): ntfy system topic and the HA event entity.
enum class AlertKind : uint8_t { Alert, Reminder, Cleared, Test, System, Summary };

// Plain data so it can travel through FreeRTOS queues.
struct AlertEvent {
  AlertKind kind;
  bool isLevel;       // rule type: false = rate, true = level
  uint8_t metric;     // level rules: 0 sea-level pressure, 1 temperature, 2 humidity, 3 local pressure
  int8_t dir;         // rate: 1 rise, -1 fall; level: 1 above, -1 below
  uint8_t priority;   // ntfy priority 1..5
  uint8_t dests;      // DEST_* bit mask (Config.h)
  uint8_t ruleId;     // 0 for tests
  bool simulated;     // caused by the simulation (POST /api/sim): "[SIM]" in titles
  uint16_t windowMin;
  float value;        // rate (mbar/hr) or level (mbar) that triggered it
  float threshold;    // rule threshold (positive)
  float pressure;     // current pressure, mbar
  float tempC;        // Test: current temperature, NAN if unknown
  float humidity;     // Test: current humidity, NAN without a humidity sensor
  uint32_t t;         // epoch
  char rule[32];      // rule name (System: short title, e.g. "Started")
  char text[256];     // System: message body
  char tag[24];       // System: ntfy tag (emoji short code)
};

// Sends alerts to the destinations each rule selects:
//  - ntfy, Discord, generic webhook: HTTP(S) from a background task (with retries)
//  - Home Assistant: MQTT event entity (handled by MqttHA in the main loop)
namespace Notify {
void begin();
void dispatch(const AlertEvent& ev);
// Queue a system message to ntfy (if ntfy and system messages are enabled). Priority 1..5.
void system(const char* title, const String& text, uint8_t priority, const char* tag);
// Daily summary: ntfy alert topic (priority 2), Discord and webhook; not Home Assistant.
void summary(const String& text);
String status();
// HA event_type: rising / falling / above / below / cleared / test (system: "system")
const char* eventType(const AlertEvent& ev);
String title(const AlertEvent& ev, const String& deviceName);
String message(const AlertEvent& ev);
}  // namespace Notify
