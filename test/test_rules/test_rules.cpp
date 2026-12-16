// Unit tests for the alert rule state machine (src/RuleLogic.h), with a fake clock.
//   On a PC with gcc:      pio test -e native
//   On the board (COM6):   pio test -e esp32s3-n16r8 --upload-port COM6   (then re-flash the firmware)
#include <unity.h>

#include "../../src/RuleLogic.h"

using namespace RuleLogic;

static const uint32_t T0 = 1800000000;  // any valid epoch
static const uint32_t MIN = 60;

static Params rate(int8_t dir, float thr) {
  Params p;
  p.isLevel = false;
  p.dir = dir;
  p.threshold = thr;
  p.clearPct = 75;
  p.cooldownMin = 60;
  return p;
}

static Params level(int8_t dir, float thr, float hyst) {
  Params p;
  p.isLevel = true;
  p.dir = dir;
  p.threshold = thr;
  p.hysteresis = hyst;
  p.cooldownMin = 60;
  return p;
}

void setUp() {}
void tearDown() {}

// ---- rate rules ----

void test_rate_fall_fires_and_clears() {
  Params p = rate(-1, 1.5f);
  State s;
  TEST_ASSERT_FALSE(step(p, s, -1.0f, T0).alert);
  Result r = step(p, s, -1.6f, T0 + MIN);
  TEST_ASSERT_TRUE(r.alert);
  TEST_ASSERT_EQUAL_INT8(-1, r.dir);
  // still beyond the clear point (75% of 1.5 = 1.125): stays active, no repeat
  r = step(p, s, -1.2f, T0 + 2 * MIN);
  TEST_ASSERT_FALSE(r.alert);
  TEST_ASSERT_FALSE(r.cleared);
  TEST_ASSERT_EQUAL_INT8(-1, s.st);
  r = step(p, s, -1.0f, T0 + 3 * MIN);
  TEST_ASSERT_TRUE(r.cleared);
  TEST_ASSERT_EQUAL_INT8(-1, r.clearedDir);
  TEST_ASSERT_EQUAL_INT8(0, s.st);
}

void test_rate_fall_ignores_rise() {
  Params p = rate(-1, 1.5f);
  State s;
  TEST_ASSERT_FALSE(step(p, s, 3.0f, T0).alert);
  TEST_ASSERT_EQUAL_INT8(0, s.st);
}

void test_rate_either_direction() {
  Params p = rate(0, 1.5f);
  State s;
  Result r = step(p, s, 2.0f, T0);
  TEST_ASSERT_TRUE(r.alert);
  TEST_ASSERT_EQUAL_INT8(1, r.dir);
}

void test_rate_threshold_is_inclusive() {
  Params p = rate(1, 1.5f);
  State s;
  TEST_ASSERT_TRUE(step(p, s, 1.5f, T0).alert);
}

void test_no_cleared_message_when_disabled() {
  Params p = rate(-1, 1.5f);
  p.notifyClear = false;
  State s;
  step(p, s, -2.0f, T0);
  Result r = step(p, s, 0.0f, T0 + MIN);
  TEST_ASSERT_FALSE(r.cleared);
  TEST_ASSERT_EQUAL_INT8(0, s.st);
}

void test_nan_value_changes_nothing() {
  Params p = rate(-1, 1.5f);
  State s;
  step(p, s, -2.0f, T0);
  Result r = step(p, s, NAN, T0 + MIN);
  TEST_ASSERT_FALSE(r.alert || r.cleared || r.reminder);
  TEST_ASSERT_EQUAL_INT8(-1, s.st);
}

// ---- level rules and hysteresis ----

void test_level_below_with_hysteresis() {
  Params p = level(-1, 990.0f, 1.0f);
  State s;
  TEST_ASSERT_FALSE(step(p, s, 990.5f, T0).alert);
  TEST_ASSERT_TRUE(step(p, s, 990.0f, T0 + MIN).alert);
  // back above 990 but not by the 1 mbar hysteresis: still active
  Result r = step(p, s, 990.8f, T0 + 2 * MIN);
  TEST_ASSERT_FALSE(r.cleared);
  TEST_ASSERT_EQUAL_INT8(-1, s.st);
  r = step(p, s, 991.0f, T0 + 3 * MIN);
  TEST_ASSERT_TRUE(r.cleared);
}

void test_level_above_temperature() {
  Params p = level(1, 30.0f, 2.0f);  // e.g. temperature above 30 °C, clears below 28
  State s;
  TEST_ASSERT_TRUE(step(p, s, 30.2f, T0).alert);
  TEST_ASSERT_FALSE(step(p, s, 28.5f, T0 + MIN).cleared);
  TEST_ASSERT_TRUE(step(p, s, 27.9f, T0 + 2 * MIN).cleared);
}

void test_frost_rule() {
  Params p = level(-1, 2.0f, 1.0f);  // temperature below 2 °C
  State s;
  TEST_ASSERT_FALSE(step(p, s, 2.5f, T0).alert);
  TEST_ASSERT_TRUE(step(p, s, 1.8f, T0 + MIN).alert);
}

// ---- hold time ----

void test_hold_waits_then_fires() {
  Params p = rate(-1, 1.5f);
  p.holdMin = 30;
  State s;
  for (uint32_t m = 0; m < 30; m++) {
    Result r = step(p, s, -2.0f, T0 + m * MIN);
    TEST_ASSERT_FALSE_MESSAGE(r.alert, "fired before the hold time");
    TEST_ASSERT_NOT_EQUAL(0, s.pendingSince);
  }
  Result r = step(p, s, -2.0f, T0 + 30 * MIN);
  TEST_ASSERT_TRUE(r.alert);
  TEST_ASSERT_EQUAL_UINT32(0, s.pendingSince);
}

void test_hold_restarts_when_condition_drops() {
  Params p = level(-1, 990.0f, 1.0f);
  p.holdMin = 10;
  State s;
  step(p, s, 989.0f, T0);
  step(p, s, 989.0f, T0 + 9 * MIN);
  step(p, s, 991.0f, T0 + 10 * MIN);  // condition gone: timer resets
  TEST_ASSERT_EQUAL_UINT32(0, s.pendingSince);
  TEST_ASSERT_FALSE(step(p, s, 989.0f, T0 + 11 * MIN).alert);
  TEST_ASSERT_FALSE(step(p, s, 989.0f, T0 + 20 * MIN).alert);  // 9 min into the new hold
  TEST_ASSERT_TRUE(step(p, s, 989.0f, T0 + 21 * MIN).alert);
}

void test_hold_does_not_delay_clearing() {
  Params p = level(-1, 990.0f, 1.0f);
  p.holdMin = 10;
  State s;
  step(p, s, 989.0f, T0);
  TEST_ASSERT_TRUE(step(p, s, 989.0f, T0 + 10 * MIN).alert);
  TEST_ASSERT_TRUE(step(p, s, 992.0f, T0 + 11 * MIN).cleared);
}

void test_hold_no_cleared_for_unfired_episode() {
  Params p = level(-1, 990.0f, 1.0f);
  p.holdMin = 10;
  State s;
  step(p, s, 989.0f, T0);
  Result r = step(p, s, 992.0f, T0 + 5 * MIN);  // dropped before the hold ended
  TEST_ASSERT_FALSE(r.cleared);
  TEST_ASSERT_FALSE(r.alert);
}

// ---- cooldown ----

void test_cooldown_delays_second_alert() {
  Params p = rate(-1, 1.5f);  // cooldown 60 min
  State s;
  TEST_ASSERT_TRUE(step(p, s, -2.0f, T0).alert);
  TEST_ASSERT_TRUE(step(p, s, 0.0f, T0 + 10 * MIN).cleared);
  // active again 20 min after the first alert: inside the cooldown, so no alert yet
  Result r = step(p, s, -2.0f, T0 + 20 * MIN);
  TEST_ASSERT_FALSE(r.alert);
  TEST_ASSERT_EQUAL_INT8(-1, s.st);
  TEST_ASSERT_FALSE(step(p, s, -2.0f, T0 + 59 * MIN).alert);
  // cooldown over and still active: it fires now
  r = step(p, s, -2.0f, T0 + 60 * MIN);
  TEST_ASSERT_TRUE(r.alert);
  TEST_ASSERT_EQUAL_INT8(-1, r.dir);
}

void test_no_cleared_for_episode_suppressed_by_cooldown() {
  Params p = rate(-1, 1.5f);
  State s;
  step(p, s, -2.0f, T0);
  step(p, s, 0.0f, T0 + 5 * MIN);
  step(p, s, -2.0f, T0 + 10 * MIN);  // suppressed by the cooldown
  Result r = step(p, s, 0.0f, T0 + 15 * MIN);
  TEST_ASSERT_FALSE_MESSAGE(r.cleared, "cleared sent for an alert that was never sent");
}

void test_zero_cooldown() {
  Params p = rate(-1, 1.5f);
  p.cooldownMin = 0;
  State s;
  TEST_ASSERT_TRUE(step(p, s, -2.0f, T0).alert);
  step(p, s, 0.0f, T0 + MIN);
  TEST_ASSERT_TRUE(step(p, s, -2.0f, T0 + 2 * MIN).alert);
}

// ---- reminders ----

void test_reminders_while_active() {
  Params p = rate(-1, 1.5f);
  p.repeatMin = 30;
  State s;
  TEST_ASSERT_TRUE(step(p, s, -2.0f, T0).alert);
  TEST_ASSERT_FALSE(step(p, s, -2.0f, T0 + 29 * MIN).reminder);
  Result r = step(p, s, -2.0f, T0 + 30 * MIN);
  TEST_ASSERT_TRUE(r.reminder);
  TEST_ASSERT_FALSE(r.alert);
  TEST_ASSERT_FALSE(step(p, s, -2.0f, T0 + 31 * MIN).reminder);
  TEST_ASSERT_TRUE(step(p, s, -2.0f, T0 + 60 * MIN).reminder);
}

void test_no_reminders_when_off() {
  Params p = rate(-1, 1.5f);
  State s;
  step(p, s, -2.0f, T0);
  for (uint32_t m = 1; m < 300; m += 7) TEST_ASSERT_FALSE(step(p, s, -2.0f, T0 + m * MIN).reminder);
}

// ---- direction flip, disable ----

void test_either_flip_clears_then_alerts() {
  Params p = rate(0, 1.5f);
  p.cooldownMin = 0;
  State s;
  step(p, s, 2.0f, T0);
  Result r = step(p, s, -2.0f, T0 + MIN);  // rising -> falling in one step
  TEST_ASSERT_TRUE(r.cleared);
  TEST_ASSERT_EQUAL_INT8(1, r.clearedDir);
  TEST_ASSERT_TRUE(r.alert);
  TEST_ASSERT_EQUAL_INT8(-1, r.dir);
}

void test_disable_forgets_episode() {
  Params p = rate(-1, 1.5f);
  State s;
  step(p, s, -2.0f, T0);
  disable(s);
  TEST_ASSERT_EQUAL_INT8(0, s.st);
  TEST_ASSERT_FALSE(s.notified);
}

// ---- LED "approaching" ----

void test_is_near() {
  Params p = rate(-1, 2.0f);
  TEST_ASSERT_TRUE(isNear(p, -1.6f, 75));   // 75% of 2.0 = 1.5
  TEST_ASSERT_FALSE(isNear(p, -1.4f, 75));
  TEST_ASSERT_FALSE(isNear(p, 1.8f, 75));   // wrong direction
  TEST_ASSERT_FALSE(isNear(p, -1.9f, 0));   // off
  Params l = level(-1, 990.0f, 1.0f);
  TEST_ASSERT_TRUE(isNear(l, 990.9f, 75));
  TEST_ASSERT_FALSE(isNear(l, 991.1f, 75));
}

static int runAll() {
  UNITY_BEGIN();
  RUN_TEST(test_rate_fall_fires_and_clears);
  RUN_TEST(test_rate_fall_ignores_rise);
  RUN_TEST(test_rate_either_direction);
  RUN_TEST(test_rate_threshold_is_inclusive);
  RUN_TEST(test_no_cleared_message_when_disabled);
  RUN_TEST(test_nan_value_changes_nothing);
  RUN_TEST(test_level_below_with_hysteresis);
  RUN_TEST(test_level_above_temperature);
  RUN_TEST(test_frost_rule);
  RUN_TEST(test_hold_waits_then_fires);
  RUN_TEST(test_hold_restarts_when_condition_drops);
  RUN_TEST(test_hold_does_not_delay_clearing);
  RUN_TEST(test_hold_no_cleared_for_unfired_episode);
  RUN_TEST(test_cooldown_delays_second_alert);
  RUN_TEST(test_no_cleared_for_episode_suppressed_by_cooldown);
  RUN_TEST(test_zero_cooldown);
  RUN_TEST(test_reminders_while_active);
  RUN_TEST(test_no_reminders_when_off);
  RUN_TEST(test_either_flip_clears_then_alerts);
  RUN_TEST(test_disable_forgets_episode);
  RUN_TEST(test_is_near);
  return UNITY_END();
}

#ifdef ARDUINO
#include <Arduino.h>
void setup() {
  delay(2000);  // let the test runner open the serial port
  runAll();
}
void loop() {}
#else
int main() { return runAll(); }
#endif
