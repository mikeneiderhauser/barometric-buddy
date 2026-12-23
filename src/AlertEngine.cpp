#include "AlertEngine.h"

#include <vector>

#include "Config.h"
#include "History.h"
#include "Notify.h"
#include "RuleLogic.h"
#include "MqttHA.h"
#include "Shared.h"

namespace {
struct RuleState {
  uint8_t id = 0;
  RuleLogic::State rs;
  bool valid = false;       // last value available
  float value = NAN;        // last rate or level
};

std::vector<RuleState> states;
SemaphoreHandle_t mtx = nullptr;
volatile int8_t ledDir = 0;
volatile bool ledNearFlag = false;

// Simulation (POST /api/sim): fake readings for the rules only, never history / HA state / dashboard
// readings. NAN = use the real value. Guarded by mtx.
struct Sim {
  bool on = false;
  uint32_t untilMs = 0, startedMs = 0;
  float pressure = NAN, rate = NAN, tempC = NAN, humidity = NAN;
} sim;
volatile bool evalNow = false;  // re-evaluate on the next loop() (sim started / stopped)
volatile bool simEnding = false;  // stopped: loop() sends "[SIM] ... cleared" for active rules, then resets
// Last real inputs, for that immediate re-evaluation
uint32_t lastNow = 0;
float lastP = NAN, lastSl = NAN, lastT = NAN, lastH = NAN;

RuleLogic::Params paramsOf(const AlertRule& r) {
  RuleLogic::Params p;
  p.isLevel = r.isLevel;
  p.dir = r.dir;
  p.threshold = r.threshold;
  p.hysteresis = r.hysteresis;
  p.clearPct = r.clearPct;
  p.holdMin = r.holdMin;
  p.cooldownMin = r.cooldownMin;
  p.repeatMin = r.repeatMin;
  p.notifyClear = r.notifyClear;
  return p;
}

RuleState& stateFor(uint8_t id) {
  for (RuleState& s : states)
    if (s.id == id) return s;
  states.push_back(RuleState());
  states.back().id = id;
  return states.back();
}

void fire(AlertKind kind, const AlertRule& r, float value, float pressure, uint32_t now, int8_t dir,
          bool simulated) {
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
  ev.simulated = simulated;
  strlcpy(ev.rule, r.name.c_str(), sizeof(ev.rule));
  Notify::dispatch(ev);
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
  lastNow = now;
  lastP = pressure;
  lastSl = seaLevel;
  lastT = tempC;
  lastH = humidity;
  const bool simOn = sim.on;
  if (simOn) {  // simulated values replace the real ones for the rules
    if (!isnan(sim.pressure)) seaLevel = pressure = sim.pressure;  // level and local rules alike
    if (!isnan(sim.tempC)) tempC = sim.tempC;
    if (!isnan(sim.humidity)) humidity = sim.humidity;
  }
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
      v = r.metric == 1 ? tempC : (r.metric == 2 ? humidity : (r.metric == 3 ? pressure : seaLevel));
      s.valid = !isnan(v);
    } else if (simOn && !isnan(sim.rate)) {
      v = sim.rate;
      s.valid = true;
    } else {
      s.valid = History::computeRate(now, r.windowMin, v);
    }
    s.value = s.valid ? v : NAN;

    if (!r.enabled) {
      RuleLogic::disable(s.rs);
      continue;
    }
    if (!s.valid) continue;

    RuleLogic::Result res = RuleLogic::step(paramsOf(r), s.rs, v, now);
    if (res.cleared) fire(AlertKind::Cleared, r, v, pressure, now, res.clearedDir, simOn);
    if (res.alert) fire(AlertKind::Alert, r, v, pressure, now, res.dir, simOn);
    if (res.reminder) fire(AlertKind::Reminder, r, v, pressure, now, res.dir, simOn);
  }

  // LED summary: active rules (even if the value is momentarily unavailable), else "approaching"
  for (const AlertRule& r : rules) {
    if (!r.enabled || !r.led) continue;
    const RuleState& s = stateFor(r.id);
    if (s.rs.st != 0) newLedDir = (newLedDir < 0 || s.rs.st < 0) ? -1 : 1;
    else if (nearPct && s.valid && RuleLogic::isNear(paramsOf(r), s.value, nearPct)) newLedNear = true;
  }
  ledDir = newLedDir;
  ledNearFlag = newLedNear;
}

int8_t ledActiveDir() { return ledDir; }
bool ledNear() { return ledNearFlag; }

bool rising() {
  Lock l(mtx);
  for (const RuleState& s : states)
    if (s.rs.st > 0) {
      Lock c(cfgMutex);
      for (const AlertRule& r : cfg.rules)
        if (r.id == s.id && !r.isLevel) return true;
    }
  return false;
}

bool falling() {
  Lock l(mtx);
  for (const RuleState& s : states)
    if (s.rs.st < 0) {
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
    if (!s.rs.st) continue;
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
        o["active"] = s.rs.st != 0;
        if (s.valid) o["value"] = serialized(String(s.value, r.isLevel ? 1 : 2));
        o["pending"] = s.rs.pendingSince != 0;  // condition met, waiting out the hold time
      }
  }
}

// ---- Simulation ----

void simStart(float pressure, float rate, float tempC, float humidity, uint16_t minutes) {
  Lock l(mtx);
  sim.on = true;
  sim.pressure = pressure;
  sim.rate = rate;
  sim.tempC = tempC;
  sim.humidity = humidity;
  sim.startedMs = millis();
  sim.untilMs = sim.startedMs + (uint32_t)minutes * 60000UL;
  states.clear();  // fresh rule state: no cooldown left over from real alerts
  evalNow = true;
  Serial.printf("[sim] started for %u min: p=%.1f rate=%.2f t=%.1f h=%.0f\n", minutes, pressure, rate, tempC,
                humidity);
}

void simStop() {
  Lock l(mtx);
  if (!sim.on || simEnding) return;
  simEnding = true;  // finished by loop() in the main task, which can send messages
  Serial.println("[sim] stopping");
}

// Close the simulated episodes ("[SIM] ... cleared") and go back to real readings with fresh state,
// so a real alert can fire right away.
void finishSim() {
  std::vector<AlertRule> rules;
  {
    Lock c(cfgMutex);
    rules = cfg.rules;
  }
  Lock l(mtx);
  for (const AlertRule& r : rules)
    for (const RuleState& s : states)
      if (s.id == r.id && r.enabled && s.rs.st != 0 && s.rs.notified && r.notifyClear)
        fire(AlertKind::Cleared, r, s.value, lastP, timeValid() ? nowEpoch() : lastNow, s.rs.st, true);
  sim = Sim();
  states.clear();
  simEnding = false;
  evalNow = true;
  Serial.println("[sim] stopped");
}

bool simActive() { return sim.on; }

void simJson(JsonObject o) {
  Lock l(mtx);
  o["on"] = sim.on;
  if (!sim.on) return;
  o["left"] = (int32_t)(sim.untilMs - millis()) / 1000;
  if (!isnan(sim.pressure)) o["pressure"] = sim.pressure;
  if (!isnan(sim.rate)) o["rate"] = sim.rate;
  if (!isnan(sim.tempC)) o["temp"] = sim.tempC;
  if (!isnan(sim.humidity)) o["humidity"] = sim.humidity;
}

void loop() {
  if (sim.on && (int32_t)(millis() - sim.untilMs) >= 0) simStop();  // expired
  if (simEnding) finishSim();
  if (!evalNow) return;
  uint32_t now;
  float p, sl, t, h;
  {
    Lock l(mtx);
    evalNow = false;
    now = lastNow;
    p = lastP;
    sl = lastSl;
    t = lastT;
    h = lastH;
  }
  if (!now || !timeValid()) return;  // no minute evaluated yet: the next one picks it up
  // Same minute's inputs, current time (hold / cooldown count from now)
  evaluate(nowEpoch(), p, sl, t, h);
  MqttHA::publishState();
}

}  // namespace AlertEngine
