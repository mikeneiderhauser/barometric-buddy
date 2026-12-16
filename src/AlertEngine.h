#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

// Evaluates every alert rule from the config once per minute.
// Each rule keeps its own state, cooldown and reminder timer, keyed by rule id.
namespace AlertEngine {
void begin();
void evaluate(uint32_t now, float pressure, float seaLevel);
bool rising();          // any rate rule active in the rising direction
bool falling();         // any rate rule active in the falling direction
String activeNames();   // "Falling fast, Below 990" or "none"
void rulesJson(JsonArray out);  // per-rule live state for the dashboard
}  // namespace AlertEngine
