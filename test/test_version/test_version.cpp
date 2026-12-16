// Unit tests for src/Version.h (update check version comparison).
#include <unity.h>

#include "../../src/Version.h"

void setUp() {}
void tearDown() {}

void test_parse_release() {
  Version::Parsed v = Version::parse("v1.2.3");
  TEST_ASSERT_TRUE(v.ok);
  TEST_ASSERT_EQUAL(1, v.part[0]);
  TEST_ASSERT_EQUAL(2, v.part[1]);
  TEST_ASSERT_EQUAL(3, v.part[2]);
  TEST_ASSERT_FALSE(v.pre);
}

void test_parse_short_and_untagged() {
  Version::Parsed v = Version::parse("2.1");
  TEST_ASSERT_TRUE(v.ok);
  TEST_ASSERT_EQUAL(0, v.part[2]);
  TEST_ASSERT_FALSE(Version::parse("abc1234").ok);
  TEST_ASSERT_FALSE(Version::parse("dev").ok);
  TEST_ASSERT_FALSE(Version::parse("").ok);
  TEST_ASSERT_FALSE(Version::parse(nullptr).ok);
}

void test_newer_by_number() {
  TEST_ASSERT_TRUE(Version::isNewer("v1.2.4", "1.2.3"));
  TEST_ASSERT_TRUE(Version::isNewer("v1.10.0", "1.9.9"));  // numeric, not string order
  TEST_ASSERT_TRUE(Version::isNewer("v2.0.0", "1.99.99"));
  TEST_ASSERT_FALSE(Version::isNewer("v1.2.3", "1.2.3"));
  TEST_ASSERT_FALSE(Version::isNewer("v1.2.2", "1.2.3"));
}

void test_git_describe_builds() {
  // a dev build 4 commits past 1.2.3 is not behind the 1.2.3 release, but is behind 1.2.4
  TEST_ASSERT_FALSE(Version::isNewer("v1.2.3", "1.2.3-4-gabc1234"));
  TEST_ASSERT_FALSE(Version::isNewer("v1.2.3", "1.2.3-4-gabc1234-dirty"));
  TEST_ASSERT_FALSE(Version::isNewer("v1.2.3", "1.2.3-dirty"));
  TEST_ASSERT_TRUE(Version::isNewer("v1.2.4", "1.2.3-4-gabc1234"));
}

void test_prereleases() {
  TEST_ASSERT_TRUE(Version::isNewer("v1.3.0", "1.3.0-rc1"));
  TEST_ASSERT_TRUE(Version::isNewer("v0.1.0", "0.0.0-dev"));
  TEST_ASSERT_FALSE(Version::isNewer("v1.3.0-rc1", "1.3.0"));
  TEST_ASSERT_TRUE(Version::parse("1.3.0-rc1").pre);
  TEST_ASSERT_TRUE(Version::parse("1.3.0-4-gzzz").pre);  // not a hex hash: treated as a pre-release
}

void test_untagged_never_offers() {
  TEST_ASSERT_FALSE(Version::isNewer("v9.9.9", "7b7554e"));
  TEST_ASSERT_FALSE(Version::isNewer("v9.9.9", "7b7554e-dirty"));
  TEST_ASSERT_FALSE(Version::isNewer("v9.9.9", "1234567"));  // an all-digit hash
  TEST_ASSERT_FALSE(Version::parse("7").ok);
  TEST_ASSERT_FALSE(Version::isNewer("latest", "1.0.0"));
}

int runTests() {
  UNITY_BEGIN();
  RUN_TEST(test_parse_release);
  RUN_TEST(test_parse_short_and_untagged);
  RUN_TEST(test_newer_by_number);
  RUN_TEST(test_git_describe_builds);
  RUN_TEST(test_prereleases);
  RUN_TEST(test_untagged_never_offers);
  return UNITY_END();
}

#ifdef ARDUINO
#include <Arduino.h>
void setup() {
  delay(2000);
  runTests();
}
void loop() {}
#else
int main() { return runTests(); }
#endif
