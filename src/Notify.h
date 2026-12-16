#pragma once
#include <Arduino.h>

enum class AlertKind : uint8_t { Alert, Reminder, Cleared, Test };

// Plain data so it can travel through FreeRTOS queues.
struct AlertEvent {
  AlertKind kind;
  bool isLevel;       // rule type: false = rate, true = level
  int8_t dir;         // rate: 1 rise, -1 fall; level: 1 above, -1 below
  uint8_t priority;   // ntfy priority 1..5
  uint8_t dests;      // DEST_* bit mask (Config.h)
  uint8_t ruleId;     // 0 for tests
  uint16_t windowMin;
  float value;        // rate (mbar/hr) or level (mbar) that triggered it
  float threshold;    // rule threshold (positive)
  float pressure;     // current pressure, mbar
  uint32_t t;         // epoch
  char rule[32];      // rule name
};

// Sends alerts to the destinations each rule selects:
//  - ntfy, Discord, generic webhook: HTTP(S) from a background task (with retries)
//  - Home Assistant: MQTT event entity (handled by MqttHA in the main loop)
namespace Notify {
void begin();
void dispatch(const AlertEvent& ev);
String status();
// HA event_type: rising / falling / above / below / cleared / test
const char* eventType(const AlertEvent& ev);
String title(const AlertEvent& ev, const String& deviceName);
String message(const AlertEvent& ev);
}  // namespace Notify
