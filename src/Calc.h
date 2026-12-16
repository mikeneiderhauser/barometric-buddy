#pragma once
// Pressure maths as plain C++ (no Arduino), shared by the firmware and the unit tests in test/.
#include <math.h>
#include <stdint.h>

namespace Calc {

// Sea-level pressure from station pressure (mbar) and altitude (m), international barometric formula.
inline float seaLevel(float p, float altM) {
  if (isnan(p) || altM == 0) return p;
  return p / powf(1.0f - altM / 44330.0f, 5.255f);
}

// Least-squares slope of pressure over time, in mbar per hour. Feed the points of the window, newest
// first or in any order, then call result().
struct RateFit {
  double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
  uint32_t oldestT = 0, newestT = 0;
  uint32_t ref = 0;  // times are taken relative to this (keeps the doubles precise)

  explicit RateFit(uint32_t now) : ref(now) {}

  void add(uint32_t t, float p) {
    if (isnan(p)) return;
    double x = ((double)t - (double)ref) / 3600.0;  // hours
    n += 1;
    sx += x;
    sy += p;
    sxx += x * x;
    sxy += x * p;
    if (!oldestT || t < oldestT) oldestT = t;
    if (t > newestT) newestT = t;
  }

  // Needs at least 5 points spanning 80% of the window; false otherwise.
  bool result(uint16_t windowMin, float& rate) const {
    if (n < 5 || (newestT - oldestT) < (uint32_t)windowMin * 60 * 8 / 10) return false;
    double denom = n * sxx - sx * sx;
    if (denom <= 0) return false;
    rate = (float)((n * sxy - sx * sy) / denom);
    return true;
  }
};

// 3-hour tendency in words, from the change over 3 hours in mbar (WMO-style bands; same as the web UI).
inline const char* tendency(float d3h) {
  float a = fabsf(d3h);
  if (a < 0.1f) return "steady";
  bool up = d3h > 0;
  if (a < 1.6f) return up ? "rising slowly" : "falling slowly";
  if (a < 3.6f) return up ? "rising" : "falling";
  if (a < 6.0f) return up ? "rising quickly" : "falling quickly";
  return up ? "rising very rapidly" : "falling very rapidly";
}

}  // namespace Calc
