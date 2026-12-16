// Unit tests for the pressure maths (src/Calc.h): sea-level pressure, least-squares rate, tendency words.
//   On a PC with gcc:      pio test -e native
//   On the board (COM6):   pio test -e esp32s3-n16r8 --upload-port COM6 --test-port COM6
#include <unity.h>

#include "../../src/Calc.h"

static const uint32_t NOW = 1800000000;

void setUp() {}
void tearDown() {}

void test_sea_level_zero_altitude_is_station() {
  TEST_ASSERT_EQUAL_FLOAT(1000.0f, Calc::seaLevel(1000.0f, 0));
}

void test_sea_level_known_values() {
  // barometric formula: 977.2 mbar at 300 m -> 1012.70; 973.0 at 370 m -> 1016.81
  TEST_ASSERT_FLOAT_WITHIN(0.05f, 1012.70f, Calc::seaLevel(977.2f, 300));
  TEST_ASSERT_FLOAT_WITHIN(0.05f, 1016.81f, Calc::seaLevel(973.0f, 370));
  // higher altitude adds more
  TEST_ASSERT_TRUE(Calc::seaLevel(973.0f, 370) > Calc::seaLevel(973.0f, 300));
  TEST_ASSERT_TRUE(isnan(Calc::seaLevel(NAN, 300)));
}

// Points once a minute with a constant slope (mbar/hr), over `minutes`, ending at NOW.
static Calc::RateFit line(float slopePerHr, uint16_t minutes, float noise = 0) {
  Calc::RateFit f(NOW);
  for (int m = minutes; m >= 0; m--) {
    float wobble = noise ? ((m % 2) ? noise : -noise) : 0;
    f.add(NOW - m * 60, 1000.0f - slopePerHr * m / 60.0f + wobble);
  }
  return f;
}

void test_rate_of_a_straight_line() {
  float r = 0;
  TEST_ASSERT_TRUE(line(-1.8f, 60).result(60, r));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, -1.8f, r);
  TEST_ASSERT_TRUE(line(2.5f, 180).result(180, r));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 2.5f, r);
}

void test_rate_flat_is_zero() {
  float r = 1;
  TEST_ASSERT_TRUE(line(0, 60).result(60, r));
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.0f, r);
}

void test_rate_averages_out_noise() {
  float r = 0;
  TEST_ASSERT_TRUE(line(-1.0f, 60, 0.15f).result(60, r));  // ±0.15 mbar sensor noise
  TEST_ASSERT_FLOAT_WITHIN(0.05f, -1.0f, r);
}

void test_rate_needs_five_points() {
  Calc::RateFit f(NOW);
  for (int i = 0; i < 4; i++) f.add(NOW - i * 900, 1000.0f);  // 4 points over 45 min
  float r;
  TEST_ASSERT_FALSE(f.result(60, r));
}

void test_rate_needs_80_percent_coverage() {
  float r;
  TEST_ASSERT_FALSE(line(-1.0f, 47).result(60, r));  // 47 of 60 min
  TEST_ASSERT_TRUE(line(-1.0f, 48).result(60, r));   // exactly 80%
}

void test_rate_skips_nan_points() {
  Calc::RateFit f = line(-1.2f, 60);
  f.add(NOW - 30, NAN);
  float r = 0;
  TEST_ASSERT_TRUE(f.result(60, r));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, -1.2f, r);
}

void test_tendency_words() {
  TEST_ASSERT_EQUAL_STRING("steady", Calc::tendency(0.05f));
  TEST_ASSERT_EQUAL_STRING("falling slowly", Calc::tendency(-1.0f));
  TEST_ASSERT_EQUAL_STRING("rising", Calc::tendency(2.0f));
  TEST_ASSERT_EQUAL_STRING("falling quickly", Calc::tendency(-4.0f));
  TEST_ASSERT_EQUAL_STRING("rising very rapidly", Calc::tendency(7.0f));
}

static int runAll() {
  UNITY_BEGIN();
  RUN_TEST(test_sea_level_zero_altitude_is_station);
  RUN_TEST(test_sea_level_known_values);
  RUN_TEST(test_rate_of_a_straight_line);
  RUN_TEST(test_rate_flat_is_zero);
  RUN_TEST(test_rate_averages_out_noise);
  RUN_TEST(test_rate_needs_five_points);
  RUN_TEST(test_rate_needs_80_percent_coverage);
  RUN_TEST(test_rate_skips_nan_points);
  RUN_TEST(test_tendency_words);
  return UNITY_END();
}

#ifdef ARDUINO
#include <Arduino.h>
void setup() {
  delay(2000);
  runAll();
}
void loop() {}
#else
int main() { return runAll(); }
#endif
