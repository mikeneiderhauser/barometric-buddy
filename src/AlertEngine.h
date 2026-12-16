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
void loop();            // main loop: simulation expiry, immediate re-evaluation when it starts / stops

// Simulation for testing rules (POST /api/sim): the given values (NAN = real) replace the readings the
// rules see, for `minutes`. Not written to history, HA state or the dashboard readings; events it causes
// are marked simulated ("[SIM]" in titles). Rule state is reset when it starts and when it ends.
// pressure = sea-level pressure (level rules); rate = mbar/hr for every rate rule.
void simStart(float pressure, float rate, float tempC, float humidity, uint16_t minutes);
void simStop();
bool simActive();
void simJson(JsonObject o);
}  // namespace AlertEngine
