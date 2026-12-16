#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

// Evaluates every alert rule from the config once per minute.
// Each rule keeps its own state, cooldown and reminder timer, keyed by rule id.
namespace AlertEngine {
void begin();
void evaluate(uint32_t now, float pressure, float seaLevel, float tempC, float humidity);
bool rising();          // any rate rule active in the rising direction
bool falling();         // any rate rule active in the falling direction
String activeNames();   // "Falling fast, Below 990" or "none"
void rulesJson(JsonArray out);  // per-rule live state for the dashboard
// Status LED summary over enabled rules with "led" set, updated by evaluate() (lock-free reads):
int8_t ledActiveDir();  // 0 none active, -1 falling/below (wins if both), 1 rising/above
bool ledNear();         // a rule is not active but close (rate >= ledNear% of thr, level within hyst)
}  // namespace AlertEngine
