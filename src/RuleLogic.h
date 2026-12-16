#pragma once
// The alert rule state machine as plain C++ (no Arduino, no FreeRTOS), so the firmware's AlertEngine and
// the unit tests in test/ run exactly the same code. Times are epoch seconds.
#include <math.h>
#include <stdint.h>

namespace RuleLogic {

struct Params {
  bool isLevel = false;      // false: value is a rate (mbar/hr); true: a level (mbar, °C, %)
  int8_t dir = -1;           // rate: 1 rise, -1 fall, 0 either; level: 1 above, -1 below
  float threshold = 1.5f;    // rate: positive mbar/hr; level: the level
  float hysteresis = 1.0f;   // level: clears this far back past the threshold
  uint8_t clearPct = 75;     // rate: clears below threshold * clearPct %
  uint16_t holdMin = 0;      // condition must last this long before alerting
  uint16_t cooldownMin = 60; // minimum time between alerts
  uint16_t repeatMin = 0;    // reminder interval while active, 0 = off
  bool notifyClear = true;   // send "cleared" (only if the episode was notified)
};

struct State {
  int8_t st = 0;             // 0 normal, else the active direction
  uint32_t lastNotify = 0;   // epoch of the last alert / reminder, 0 = never
  bool notified = false;     // this episode was notified (gates "cleared" and reminders)
  uint32_t pendingSince = 0; // hold time: when the condition started, 0 = not waiting
};

// What one evaluation decided. More than one can happen in a step (cleared, then a new alert the
// other way).
struct Result {
  bool cleared = false;
  int8_t clearedDir = 0;
  bool alert = false;
  bool reminder = false;
  int8_t dir = 0;            // direction of the alert / reminder
};

// Next active direction given the current one and the value, ignoring hold and cooldown.
inline int8_t nextState(const Params& r, int8_t cur, float v) {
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

// Is a rule that isn't active close to its threshold, on the side that would trigger it? (status LED)
inline bool isNear(const Params& r, float v, uint8_t nearPct) {
  if (r.isLevel) {
    if (r.dir > 0) return v >= r.threshold - r.hysteresis;
    return v <= r.threshold + r.hysteresis;
  }
  if (nearPct == 0) return false;
  float n = r.threshold * nearPct / 100.0f;
  return (r.dir >= 0 && v >= n) || (r.dir <= 0 && v <= -n);
}

inline bool cooledDown(const Params& r, const State& s, uint32_t now) {
  return s.lastNotify == 0 || now - s.lastNotify >= (uint32_t)r.cooldownMin * 60;
}

// One evaluation of an enabled rule with a valid value v at time now. Updates s.
inline Result step(const Params& r, State& s, float v, uint32_t now) {
  Result out;
  if (isnan(v)) return out;
  int8_t prev = s.st;
  int8_t next = nextState(r, prev, v);

  // Hold time: a new alert only fires once the condition has lasted holdMin minutes
  if (prev == 0 && next != 0 && r.holdMin) {
    if (!s.pendingSince) s.pendingSince = now;
    if (now - s.pendingSince < (uint32_t)r.holdMin * 60) next = 0;  // still waiting
    else s.pendingSince = 0;                                         // held long enough
  } else {
    s.pendingSince = 0;
  }

  if (next != prev) {
    if (prev != 0 && s.notified && r.notifyClear) {
      out.cleared = true;
      out.clearedDir = prev;
    }
    s.notified = false;
    s.st = next;
    if (next != 0 && cooledDown(r, s, now)) {
      out.alert = true;
      out.dir = next;
      s.lastNotify = now;
      s.notified = true;
    }
  } else if (s.st != 0 && !s.notified && cooledDown(r, s, now)) {
    // became active during the cooldown and is still active: send it now
    out.alert = true;
    out.dir = s.st;
    s.lastNotify = now;
    s.notified = true;
  } else if (s.st != 0 && s.notified && r.repeatMin > 0 && now - s.lastNotify >= (uint32_t)r.repeatMin * 60) {
    out.reminder = true;
    out.dir = s.st;
    s.lastNotify = now;
  }
  return out;
}

// A disabled rule forgets its episode (but keeps its cooldown timer).
inline void disable(State& s) {
  s.st = 0;
  s.notified = false;
  s.pendingSince = 0;
}

}  // namespace RuleLogic
