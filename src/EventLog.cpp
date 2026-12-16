#include "EventLog.h"

#include <LittleFS.h>

#include <atomic>
#include <deque>

#include "Shared.h"

namespace {
constexpr const char* PATH = "/events.json";

struct Entry {
  uint32_t t;
  String type, title, message, result;
  bool simulated;
};

SemaphoreHandle_t mtx = nullptr;
std::deque<Entry> entries;  // newest first
size_t cap = 25;
std::atomic<uint32_t> sequence{0};

void toJson(JsonArray out, size_t limit) {
  size_t n = 0;
  for (const Entry& e : entries) {
    if (limit && n++ >= limit) break;
    JsonObject o = out.add<JsonObject>();
    o["t"] = e.t;
    o["type"] = e.type;
    o["title"] = e.title;
    o["message"] = e.message;
    o["result"] = e.result;
    if (e.simulated) o["simulated"] = true;
  }
}

void save() {
  String s;
  {
    Lock l(mtx);
    JsonDocument d;
    toJson(d.to<JsonArray>(), 0);
    serializeJson(d, s);
  }
  Lock l(fsMutex);  // never with mtx held: no nesting needed
  File f = LittleFS.open(PATH, "w");
  if (!f) {
    Serial.println("[events] can't write " + String(PATH));
    return;
  }
  f.print(s);
  f.close();
}
}  // namespace

namespace EventLog {

void begin() {
  mtx = xSemaphoreCreateMutex();
  cap = psramFound() ? 50 : 25;
  JsonDocument d;
  {
    Lock l(fsMutex);
    File f = LittleFS.open(PATH, "r");
    if (!f) return;
    DeserializationError e = deserializeJson(d, f);
    f.close();
    if (e) {
      Serial.printf("[events] %s unreadable (%s), starting empty\n", PATH, e.c_str());
      return;
    }
  }
  Lock l(mtx);
  for (JsonObject o : d.as<JsonArray>()) {
    if (entries.size() >= cap) break;
    entries.push_back({o["t"] | 0u, o["type"] | "", o["title"] | "", o["message"] | "", o["result"] | "",
                       o["simulated"] | false});
  }
}

void add(uint32_t t, const char* type, const String& title, const String& message, const String& result,
         bool simulated) {
  if (!mtx) return;
  {
    Lock l(mtx);
    entries.push_front({t, type, title, message, result, simulated});
    while (entries.size() > cap) entries.pop_back();
    sequence++;
  }
  save();
}

void json(JsonArray out, size_t limit) {
  if (!mtx) return;
  Lock l(mtx);
  toJson(out, limit);
}

size_t count() {
  if (!mtx) return 0;
  Lock l(mtx);
  return entries.size();
}

uint32_t seq() { return sequence; }

void clear() {
  if (!mtx) return;
  {
    Lock l(mtx);
    entries.clear();
    sequence++;
  }
  Lock l(fsMutex);
  LittleFS.remove(PATH);
}

}  // namespace EventLog
