#include "History.h"

#include "Calc.h"

#include <LittleFS.h>
#include <esp_task_wdt.h>

#include <algorithm>
#include <vector>

#include "Shared.h"

namespace {
// 1-minute records kept in RAM: 48 h (~46 KB) in PSRAM, or 24 h (~23 KB) on boards without PSRAM
// (classic ESP32). Older data is read from the day files, so only the RAM footprint changes.
constexpr size_t RING_CAP_PSRAM = 2880;
// Without PSRAM the ring is in the heap, where a TLS connection needs ~40 KB in one piece: keep only what
// rates need (rule windows up to 6 h); charts and the daily summary read older minutes from flash.
constexpr size_t RING_CAP_NO_PSRAM = 400;
constexpr const char* DIR = "/h";

size_t ringCap = 0;  // set in begin()
HistRec* ring = nullptr;
size_t head = 0;     // next write slot
size_t cnt = 0;      // records in ring
size_t pending = 0;  // newest records not yet written to flash
SemaphoreHandle_t dataMutex = nullptr;

inline const HistRec& at(size_t i) { return ring[(head + ringCap - cnt + i) % ringCap]; }

void push(const HistRec& r) {
  ring[head] = r;
  head = (head + 1) % ringCap;
  if (cnt < ringCap) cnt++;
}

String dayPath(uint32_t day) { return String(DIR) + "/" + String(day) + ".bin"; }

// Read one day file, calling fn for each record. Locks fs per chunk.
template <typename Fn>
void readDay(uint32_t day, Fn fn) {
  HistRec buf[64];
  size_t offset = 0;
  for (;;) {
    size_t got = 0;
    {
      Lock l(fsMutex);
      File f = LittleFS.open(dayPath(day), "r");
      if (!f) return;
      if (!f.seek(offset)) {
        f.close();
        return;
      }
      got = f.read(reinterpret_cast<uint8_t*>(buf), sizeof(buf)) / sizeof(HistRec);
      f.close();
    }
    if (got == 0) return;
    for (size_t i = 0; i < got; i++) fn(buf[i]);
    offset += got * sizeof(HistRec);
    if (got < 64) return;
  }
}
}  // namespace

namespace History {

void begin() {
  dataMutex = xSemaphoreCreateMutex();
  bool psram = psramFound();
  ringCap = psram ? RING_CAP_PSRAM : RING_CAP_NO_PSRAM;
  size_t bytes = ringCap * sizeof(HistRec);
  ring = static_cast<HistRec*>(psram ? ps_malloc(bytes) : malloc(bytes));
  if (!ring) {
    ringCap = 0;
    Serial.println("[hist] ERROR: ring allocation failed");
  } else {
    Serial.printf("[hist] RAM ring: %u h in %s\n", (unsigned)(ringCap / 60), psram ? "PSRAM" : "heap");
  }
  Lock l(fsMutex);
  if (!LittleFS.exists(DIR)) LittleFS.mkdir(DIR);
}

void loadRecent(uint32_t now) {
  if (!ring) return;
  uint32_t from = now - ringCap * 60;
  uint32_t lastT = 0;
  size_t loaded = 0;
  for (uint32_t day = from / 86400; day <= now / 86400; day++) {
    readDay(day, [&](const HistRec& r) {
      if (r.t < from || r.t > now + 120 || r.t <= lastT) return;  // keep strictly increasing
      lastT = r.t;
      Lock l(dataMutex);
      push(r);
      loaded++;
    });
  }
  Serial.printf("[hist] loaded %u records from flash\n", (unsigned)loaded);
}

void add(const HistRec& r) {
  if (!ring) return;
  Lock l(dataMutex);
  if (cnt && r.t <= at(cnt - 1).t) return;  // ignore out-of-order (clock jumps)
  push(r);
  if (pending < cnt) pending++;
}

bool flush() {
  if (!ring) return false;
  std::vector<HistRec> out;
  {
    Lock l(dataMutex);
    size_t n = pending < cnt ? pending : cnt;
    out.reserve(n);
    for (size_t i = cnt - n; i < cnt; i++) out.push_back(at(i));
  }
  if (out.empty()) return true;

  // Records are written oldest first, so after a failure only the unwritten tail stays pending.
  size_t written = 0;
  bool ok = true;
  {
    Lock l(fsMutex);
    size_t i = 0;
    while (ok && i < out.size()) {
      uint32_t day = out[i].t / 86400;
      size_t j = i;
      while (j < out.size() && out[j].t / 86400 == day) j++;
      File f = LittleFS.open(dayPath(day), "a");
      if (!f) {
        ok = false;
        break;
      }
      // An earlier write cut short leaves a partial record; pad it out (t = 0 is skipped by readers)
      // so the records after it stay aligned.
      size_t partial = f.size() % sizeof(HistRec);
      if (partial) {
        static const uint8_t zeros[sizeof(HistRec)] = {};
        f.write(zeros, sizeof(HistRec) - partial);
      }
      size_t bytes = (j - i) * sizeof(HistRec);
      size_t w = f.write(reinterpret_cast<const uint8_t*>(&out[i]), bytes);
      f.close();
      written += w / sizeof(HistRec);
      if (w != bytes) ok = false;
      i = j;
    }
  }
  if (written) {
    Lock l(dataMutex);
    pending = pending >= written ? pending - written : 0;
  }
  if (!ok) Serial.println("[hist] flush failed");
  return ok;
}

bool nearlyFull() {
  Lock l(fsMutex);
  return LittleFS.totalBytes() && LittleFS.usedBytes() > LittleFS.totalBytes() * 9 / 10;
}

void prune(uint32_t now, uint16_t retentionDays) {
  uint32_t today = now / 86400;
  uint32_t cutoff = today > retentionDays ? today - retentionDays : 0;
  std::vector<uint32_t> days;
  {
    Lock l(fsMutex);
    File dir = LittleFS.open(DIR);
    if (!dir || !dir.isDirectory()) return;
    File f = dir.openNextFile();
    while (f) {
      String name = f.name();
      int slash = name.lastIndexOf('/');
      if (slash >= 0) name = name.substring(slash + 1);
      if (name.endsWith(".bin")) days.push_back(name.toInt());
      f.close();
      f = dir.openNextFile();
    }
    dir.close();
  }
  std::sort(days.begin(), days.end());

  size_t removed = 0;
  for (size_t i = 0; i < days.size(); i++) {
    bool old = days[i] < cutoff;
    bool full = false;
    {
      Lock l(fsMutex);
      full = LittleFS.totalBytes() && LittleFS.usedBytes() > LittleFS.totalBytes() * 9 / 10;
      // for space: oldest first, down to yesterday's file if need be (a 60 KB file system, e.g. a unit
      // switched from ESPHome, holds little more than two days), never today's
      if (old || (full && days[i] < today)) {
        LittleFS.remove(dayPath(days[i]));
        removed++;
        continue;
      }
    }
    if (!old && !full) break;  // sorted: nothing older remains
  }
  if (removed) Serial.printf("[hist] pruned %u day files\n", (unsigned)removed);
}

bool computeRate(uint32_t now, uint16_t windowMin, float& rate) {
  Lock l(dataMutex);
  if (cnt < 5) return false;
  uint32_t cutoff = now - (uint32_t)windowMin * 60;
  const HistRec& newest = at(cnt - 1);
  if (now - newest.t > 5 * 60) return false;  // stale

  Calc::RateFit fit(now);
  for (size_t i = cnt; i-- > 0;) {
    const HistRec& r = at(i);
    if (r.t < cutoff) break;
    fit.add(r.t, r.p);
  }
  return fit.result(windowMin, rate);  // needs 5 points over 80% of the window
}

Stats stats(uint32_t fromT, uint32_t toT) {
  Stats s;
  auto addRec = [&](const HistRec& r) {
    if (r.t < fromT || r.t > toT) return;
    s.n++;
    if (!isnan(r.p)) {
      if (isnan(s.pMin) || r.p < s.pMin) { s.pMin = r.p; s.pMinT = r.t; }
      if (isnan(s.pMax) || r.p > s.pMax) { s.pMax = r.p; s.pMaxT = r.t; }
    }
    if (!isnan(r.tc)) {
      if (isnan(s.tMin) || r.tc < s.tMin) s.tMin = r.tc;
      if (isnan(s.tMax) || r.tc > s.tMax) s.tMax = r.tc;
    }
    if (!isnan(r.rh)) {
      if (isnan(s.hMin) || r.rh < s.hMin) s.hMin = r.rh;
      if (isnan(s.hMax) || r.rh > s.hMax) s.hMax = r.rh;
    }
  };
  uint32_t ringOldest = UINT32_MAX;
  {
    Lock l(dataMutex);
    if (cnt) ringOldest = at(0).t;
  }
  if (fromT < ringOldest) {  // older minutes from flash (the ring is short without PSRAM)
    uint32_t endT = ringOldest == UINT32_MAX ? toT : (ringOldest - 1 < toT ? ringOldest - 1 : toT);
    for (uint32_t day = fromT / 86400; day <= endT / 86400; day++)
      readDay(day, [&](const HistRec& r) {
        if (r.t < ringOldest) addRec(r);
      });
  }
  Lock l(dataMutex);
  for (size_t i = 0; i < cnt; i++) addRec(at(i));
  return s;
}

size_t ramCount() {
  Lock l(dataMutex);
  return cnt;
}

size_t pendingCount() {
  Lock l(dataMutex);
  return pending;
}

void writeJson(Print& out, uint32_t fromT, uint32_t toT, size_t maxPoints) {
  struct Bucket {
    double p = 0, t = 0, h = 0;
    uint16_t np = 0, nt = 0, nh = 0;
  };
  if (toT <= fromT || maxPoints == 0) {
    out.print("{\"t\":[],\"p\":[],\"tc\":[],\"rh\":[]}");
    return;
  }
  std::vector<Bucket> b(maxPoints);
  uint32_t span = toT - fromT;

  auto addRec = [&](const HistRec& r) {
    if (r.t < fromT || r.t > toT) return;
    size_t idx = (size_t)((uint64_t)(r.t - fromT) * maxPoints / ((uint64_t)span + 1));
    Bucket& k = b[idx];
    if (!isnan(r.p)) { k.p += r.p; k.np++; }
    if (!isnan(r.tc)) { k.t += r.tc; k.nt++; }
    if (!isnan(r.rh)) { k.h += r.rh; k.nh++; }
  };

  uint32_t ringOldest = UINT32_MAX;
  {
    Lock l(dataMutex);
    if (cnt) ringOldest = at(0).t;
  }
  // Older data comes from flash
  if (fromT < ringOldest) {
    uint32_t endT = ringOldest == UINT32_MAX ? toT : (ringOldest - 1 < toT ? ringOldest - 1 : toT);
    for (uint32_t day = fromT / 86400; day <= endT / 86400; day++) {
      readDay(day, [&](const HistRec& r) {
        if (r.t < ringOldest) addRec(r);
      });
      esp_task_wdt_reset();  // AsyncTCP's task is on the 5 s task watchdog (no-op if not subscribed)
      vTaskDelay(1);
    }
  }
  {
    Lock l(dataMutex);
    for (size_t i = 0; i < cnt; i++) addRec(at(i));
  }

  auto emit = [&](const char* key, int which, int decimals) {
    out.print('"');
    out.print(key);
    out.print("\":[");
    bool first = true;
    for (size_t i = 0; i < maxPoints; i++) {
      const Bucket& k = b[i];
      if (k.np == 0 && k.nt == 0 && k.nh == 0) continue;
      if (!first) out.print(',');
      first = false;
      if (which == 0) {
        out.print((uint32_t)(fromT + ((uint64_t)span * (2 * i + 1)) / (2 * maxPoints)));
      } else {
        double sum = which == 1 ? k.p : which == 2 ? k.t : k.h;
        uint16_t n = which == 1 ? k.np : which == 2 ? k.nt : k.nh;
        if (n) out.print(sum / n, decimals);
        else out.print("null");
      }
    }
    out.print(']');
  };

  out.print('{');
  emit("t", 0, 0);
  out.print(',');
  emit("p", 1, 2);
  out.print(',');
  emit("tc", 2, 1);
  out.print(',');
  emit("rh", 3, 1);
  out.print('}');
}

size_t readDayChunk(uint32_t day, size_t offset, HistRec* buf, size_t max) {
  Lock l(fsMutex);
  File f = LittleFS.open(dayPath(day), "r");
  if (!f) return 0;
  size_t got = 0;
  if (f.seek(offset)) got = f.read(reinterpret_cast<uint8_t*>(buf), max * sizeof(HistRec)) / sizeof(HistRec);
  f.close();
  return got;
}

size_t ramSince(uint32_t afterT, HistRec* buf, size_t max) {
  Lock l(dataMutex);
  // find the first record newer than afterT (the ring is in time order)
  size_t i = cnt;
  while (i > 0 && at(i - 1).t > afterT) i--;
  size_t n = 0;
  for (; i < cnt && n < max; i++) buf[n++] = at(i);
  return n;
}

void clearAll() {
  {
    Lock l(dataMutex);
    head = cnt = pending = 0;
  }
  std::vector<String> paths;
  Lock l(fsMutex);
  File dir = LittleFS.open(DIR);
  if (dir && dir.isDirectory()) {
    File f = dir.openNextFile();
    while (f) {
      String name = f.name();
      int slash = name.lastIndexOf('/');
      if (slash >= 0) name = name.substring(slash + 1);
      paths.push_back(String(DIR) + "/" + name);
      f.close();
      f = dir.openNextFile();
    }
    dir.close();
  }
  for (auto& p : paths) LittleFS.remove(p);
}

}  // namespace History
