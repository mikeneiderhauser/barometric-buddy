#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

// Recent notifications: every alert, cleared, reminder, test, system message and daily summary the
// Notify task handled, with what each destination answered. Kept in RAM (newest first) and in
// /events.json on LittleFS so it survives a restart. Shown on the dashboard, GET /api/events.
namespace EventLog {
void begin();  // after LittleFS is mounted
// t: epoch (0 = clock not set yet). Called from the Notify task; does file I/O (fsMutex).
void add(uint32_t t, const char* type, const String& title, const String& message, const String& result,
         bool simulated);
void json(JsonArray out, size_t limit = 0);  // newest first; limit 0 = all
size_t count();
uint32_t seq();  // changes on every add / clear, so the page knows when to reload the list
void clear();
}  // namespace EventLog
