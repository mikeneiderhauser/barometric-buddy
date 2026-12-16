#pragma once
#include <Arduino.h>

// One record per minute, 16 bytes. Times are UTC epoch seconds.
struct __attribute__((packed)) HistRec {
  uint32_t t;
  float p;    // station pressure, mbar
  float tc;   // °C (offset applied)
  float rh;   // %RH (offset applied), NAN if no humidity sensor
};

namespace History {
void begin();
// Load the last 48 h from flash into RAM. Call once, after the clock is valid.
void loadRecent(uint32_t now);
void add(const HistRec& r);
// Append records not yet written to flash. Returns false on write error.
bool flush();
// Delete day files older than retention, and the oldest files if flash > 90% full.
void prune(uint32_t now, uint16_t retentionDays);
// Least-squares slope over the last windowMin minutes, in mbar/hour.
bool computeRate(uint32_t now, uint16_t windowMin, float& rate);
bool last(HistRec& out);
size_t ramCount();
size_t pendingCount();
// Bucket-averaged JSON for charts: {"t":[..],"p":[..],"tc":[..],"rh":[..]}
void writeJson(Print& out, uint32_t fromT, uint32_t toT, size_t maxPoints);
void clearAll();
}  // namespace History
