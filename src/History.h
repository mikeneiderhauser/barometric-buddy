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
bool nearlyFull();  // file system over 90 %: prune() would free day files
void prune(uint32_t now, uint16_t retentionDays);
// Least-squares slope over the last windowMin minutes, in mbar/hour.
bool computeRate(uint32_t now, uint16_t windowMin, float& rate);
size_t ramCount();
size_t pendingCount();
// Bucket-averaged JSON for charts: {"t":[..],"p":[..],"tc":[..],"rh":[..]}
void writeJson(Print& out, uint32_t fromT, uint32_t toT, size_t maxPoints);
void clearAll();
// Min / max over records in RAM with fromT <= t <= toT (for the daily summary).
struct Stats {
  size_t n = 0;
  float pMin = NAN, pMax = NAN, tMin = NAN, tMax = NAN, hMin = NAN, hMax = NAN;
  uint32_t pMinT = 0, pMaxT = 0;
};
Stats stats(uint32_t fromT, uint32_t toT);
// For streaming exports. Records of one day file from byte offset (locks fs per call):
size_t readDayChunk(uint32_t day, size_t offset, HistRec* buf, size_t max);
// Records in RAM newer than afterT, oldest first (covers the not-yet-flushed tail):
size_t ramSince(uint32_t afterT, HistRec* buf, size_t max);
}  // namespace History
