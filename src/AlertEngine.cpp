#include "AlertEngine.h"

#include <vector>

#include "Config.h"
#include "History.h"
#include "Notify.h"
#include "Shared.h"

namespace {
struct RuleState {
  uint8_t id = 0;
  int8_t st = 0;            // 0 normal, else the active direction
  uint32_t lastNotify = 0;  // epoch of last alert/reminder sent
  bool notified = false;    // was this episode notified (gates the "cleared" message)
  bool valid = false;       // last value available
  float value = NAN;        // last rate or level
  uint32_t pendingSince = 0;  // hold time: when the condition first held (0 = not pending)
};

std::vector<RuleState> states;
SemaphoreHandle_t mtx = nullptr;
volatile int8_t ledDir = 0;
volatile bool ledNearFlag = false;

// Is a rule that isn't active close to its threshold, on the side that would trigger it?
bool isNear(const AlertRule& r, float v, uint8_t nearPct) {
  if (r.isLevel) {
    if (r.dir > 0) return v >= r.threshold - r.hysteresis;
    return v <= r.threshold + r.hysteresis;
  }
  if (nearPct == 0) return false;
  float n = r.threshold * nearPct / 100.0f;
  return (r.dir >= 0 && v >= n) || (r.dir <= 0 && v <= -n);
}

RuleState& stateFor(uint8_t id) {
  for (RuleState& s : states)
    if (s.id == id) return s;
  states.push_back(RuleState());
  states.back().id = id;
  return states.back();
}

void fire(AlertKind kind, const AlertRule& r, float value, float pressure, uint32_t now,
          int8_t dir) {
  AlertEvent ev{};
  ev.kind = kind;
  ev.isLevel = r.isLevel;
  ev.metric = r.metric;
  ev.dir = dir;
  ev.priority = r.priority;
  ev.dests = r.dests;
  ev.ruleId = r.id;
  ev.windowMin = r.windowMin;
  ev.value = value;
  ev.threshold = r.threshold;
  ev.pressure = pressure;
  ev.t = now;
  ev.tempC = live.tempC;
  ev.humidity = live.humidity;
  strlcpy(ev.rule, r.name.c_str(), sizeof(ev.rule));
  Notify::dispatch(ev);
}

// Next state for a rule given its current value.
int8_t nextState(const AlertRule& r, int8_t cur, float v) {
  if (r.isLevel) {
    // above: active when v >= thr, clears below thr - hyst (mirror for below)
    if (r.dir > 0) return cur ? (v > r.threshold - r.hysteresis ? 1 : 0) : (v >= r.threshold ? 1 : 0);
    return cur ? (v < r.threshold + r.hysteresis ? -1 : 0) : (v <= r.threshold ? -1 : 0);
  }
  const float thr = r.threshold, clr = r.threshold * r.clearPct / 100.0f;
  if (cur > 0 && v < clr) cur = 0;
  if (cur < 0 && v > -clr) cur = 0;
  if (cur == 0) {
    if (r.dir >= 0 && v >= thr) return 1;
    if (r.dir <= 0 && v <= -thr) return -1;
  }
  return cur;
}
}  // namespace

namespace AlertEngine {

void begin() { mtx = xSemaphoreCreateMutex(); }

void evaluate(uint32_t now, float pressure, float seaLevel, float tempC, float humidity) {
  std::vector<AlertRule> rules;
  uint8_t nearPct;
  {
    Lock l(cfgMutex);
    rules = cfg.rules;
    nearPct = cfg.ledNear;
  }
  Lock l(mtx);
  int8_t newLedDir = 0;
  bool newLedNear = false;

  // forget state of deleted rules
  for (size_t i = 0; i < states.size();) {
    bool keep = false;
    for (const AlertRule& r : rules) keep |= r.id == states[i].id;
    if (keep) i++;
    else states.erase(states.begin() + i);
  }

  for (const AlertRule& r : rules) {
    RuleState& s = stateFor(r.id);
    float v = NAN;
    if (r.isLevel) {
      v = r.metric == 1 ? tempC : (r.metric == 2 ? humidity : seaLevel);
      s.valid = !isnan(v);
    } else {
      s.valid = History::computeRate(now, r.windowMin, v);
    }
    s.value = s.valid ? v : NAN;

    if (!r.enabled) {
      s.st = 0;
      s.notified = false;
      continue;
    }
    if (!s.valid) continue;

    int8_t prev = s.st;
    int8_t next = nextState(r, prev, v);
    // Hold time: a new alert only fires once the condition has lasted holdMin minutes
    if (prev == 0 && next != 0 && r.holdMin) {
      if (!s.pendingSince) s.pendingSince = now;
      if (now - s.pendingSince < (uint32_t)r.holdMin * 60) next = 0;  // still waiting
      else s.pendingSince = 0;                                         // held long enough: fire
    } else {
      s.pendingSince = 0;
    }

    if (next != prev) {
      if (prev != 0 && s.notified && r.notifyClear) fire(AlertKind::Cleared, r, v, pressure, now, prev);
      s.notified = false;
      s.st = next;
      if (next != 0 && (s.lastNotify == 0 || now - s.lastNotify >= (uint32_t)r.cooldownMin * 60)) {
        fire(AlertKind::Alert, r, v, pressure, now, next);
        s.lastNotify = now;
        s.notified = true;
      }
    } else if (s.st != 0 && !s.notified &&
               (s.lastNotify == 0 || now - s.lastNotify >= (uint32_t)r.cooldownMin * 60)) {
      // became active during the cooldown and is still active: send it now
      fire(AlertKind::Alert, r, v, pressure, now, s.st);
      s.lastNotify = now;
      s.notified = true;
    } else if (s.st != 0 && s.notified && r.repeatMin > 0 && now - s.lastNotify >= (uint32_t)r.repeatMin * 60) {
      fire(AlertKind::Reminder, r, v, pressure, now, s.st);
      s.lastNotify = now;
      s.notified = true;
    }
  }

  // LED summary: active rules (even if the value is momentarily unavailable), else "approaching"
  for (const AlertRule& r : rules) {
    if (!r.enabled || !r.led) continue;
    const RuleState& s = stateFor(r.id);
    if (s.st != 0) newLedDir = (newLedDir < 0 || s.st < 0) ? -1 : 1;
    else if (nearPct && s.valid && isNear(r, s.value, nearPct)) newLedNear = true;
  }
  ledDir = newLedDir;
  ledNearFlag = newLedNear;
}

int8_t ledActiveDir() { return ledDir; }
bool ledNear() { return ledNearFlag; }

bool rising() {
  Lock l(mtx);
  for (const RuleState& s : states)
    if (s.st > 0) {
      Lock c(cfgMutex);
      for (const AlertRule& r : cfg.rules)
        if (r.id == s.id && !r.isLevel) return true;
    }
  return false;
}

bool falling() {
  Lock l(mtx);
  for (const RuleState& s : states)
    if (s.st < 0) {
      Lock c(cfgMutex);
      for (const AlertRule& r : cfg.rules)
        if (r.id == s.id && !r.isLevel) return true;
    }
  return false;
}

String activeNames() {
  String out;
  Lock l(mtx);
  Lock c(cfgMutex);
  for (const RuleState& s : states) {
    if (!s.st) continue;
    for (const AlertRule& r : cfg.rules)
      if (r.id == s.id) {
        if (out.length()) out += ", ";
        out += r.name;
      }
  }
  return out.length() ? out : String("none");
}

void rulesJson(JsonArray out) {
  Lock l(mtx);
  Lock c(cfgMutex);
  for (const AlertRule& r : cfg.rules) {
    JsonObject o = out.add<JsonObject>();
    o["id"] = r.id;
    o["name"] = r.name;
    o["en"] = r.enabled;
    o["type"] = ConfigStore::typeName(r);
    o["dir"] = ConfigStore::dirName(r);
    o["thr"] = r.threshold;
    o["win"] = r.windowMin;
    o["hold"] = r.holdMin;
    o["active"] = false;
    o["value"] = nullptr;
    for (const RuleState& s : states)
      if (s.id == r.id) {
        o["active"] = s.st != 0;
        if (s.valid) o["value"] = serialized(String(s.value, r.isLevel ? 1 : 2));
        o["pending"] = s.pendingSince != 0;  // condition met, waiting out the hold time
      }
  }
}

}  // namespace AlertEngine
