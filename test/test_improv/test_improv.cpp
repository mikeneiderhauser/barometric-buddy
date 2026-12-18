// Unit tests for src/ImprovProto.h (Improv Wi-Fi serial framing).
#include <unity.h>

#include <string.h>

#include "../../src/ImprovProto.h"

using namespace improv;

void setUp() {}
void tearDown() {}

static Parser::Result feedAll(Parser& p, const std::vector<uint8_t>& bytes) {
  Parser::Result r = Parser::kNone;
  for (uint8_t b : bytes) {
    Parser::Result x = p.feed(b);
    if (x != Parser::kNone) r = x;
  }
  return r;
}

void test_state_frame_bytes() {
  // "IMPROV" 01 | type 01 | len 01 | Ready 02 | checksum E2 | '\n'
  const uint8_t want[] = {0x49, 0x4D, 0x50, 0x52, 0x4F, 0x56, 0x01, 0x01, 0x01, 0x02, 0xE2, 0x0A};
  std::vector<uint8_t> f = stateFrame(kReady);
  TEST_ASSERT_EQUAL(sizeof(want), f.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want, f.data(), sizeof(want));
}

void test_parse_wifi_settings() {
  // Spec example: 01 1E 0C {MyWirelessAP} 10 {mysecurepassword}
  std::vector<uint8_t> rpc{kWifiSettings, 0x1E, 0x0C};
  const char* ssid = "MyWirelessAP";
  const char* pass = "mysecurepassword";
  rpc.insert(rpc.end(), ssid, ssid + strlen(ssid));
  rpc.push_back(0x10);
  rpc.insert(rpc.end(), pass, pass + strlen(pass));

  Parser p;
  TEST_ASSERT_EQUAL(Parser::kFrame, feedAll(p, frame(kRpc, rpc)));
  TEST_ASSERT_EQUAL(kRpc, p.type());
  Rpc r;
  TEST_ASSERT_TRUE(parseRpc(p.data(), p.length(), r));
  TEST_ASSERT_EQUAL(kWifiSettings, r.cmd);
  TEST_ASSERT_EQUAL(2, r.args.size());
  TEST_ASSERT_EQUAL_STRING(ssid, r.args[0].c_str());
  TEST_ASSERT_EQUAL_STRING(pass, r.args[1].c_str());
}

void test_open_network_empty_password() {
  std::vector<uint8_t> rpc{kWifiSettings, 6, 4, 'h', 'o', 'm', 'e', 0};
  Rpc r;
  TEST_ASSERT_TRUE(parseRpc(rpc.data(), rpc.size(), r));
  TEST_ASSERT_EQUAL_STRING("home", r.args[0].c_str());
  TEST_ASSERT_EQUAL_STRING("", r.args[1].c_str());
}

void test_bad_rpc_rejected() {
  Rpc r;
  std::vector<uint8_t> shortLen{kWifiSettings, 10, 4, 'h', 'o'};  // length past the end
  TEST_ASSERT_FALSE(parseRpc(shortLen.data(), shortLen.size(), r));
  std::vector<uint8_t> ssidPastEnd{kWifiSettings, 3, 9, 'a', 'b'};
  TEST_ASSERT_FALSE(parseRpc(ssidPastEnd.data(), ssidPastEnd.size(), r));
  std::vector<uint8_t> emptySsid{kWifiSettings, 2, 0, 0};
  TEST_ASSERT_FALSE(parseRpc(emptySsid.data(), emptySsid.size(), r));
  std::vector<uint8_t> one{kWifiSettings};
  TEST_ASSERT_FALSE(parseRpc(one.data(), one.size(), r));
  std::vector<uint8_t> state{kGetState, 0};
  TEST_ASSERT_TRUE(parseRpc(state.data(), state.size(), r));
  TEST_ASSERT_EQUAL(kGetState, r.cmd);
}

void test_skips_noise_and_splits() {
  Parser p;
  std::vector<uint8_t> noise{'[', 'n', 'e', 't', ']', ' ', 'I', 'M', 'P', 'x', '\n', 'I'};
  TEST_ASSERT_EQUAL(Parser::kNone, feedAll(p, noise));
  // a frame right after a stray 'I'
  std::vector<uint8_t> f = frame(kRpc, {kGetState, 0});
  TEST_ASSERT_EQUAL(Parser::kFrame, feedAll(p, f));
  TEST_ASSERT_EQUAL(2, p.length());
  TEST_ASSERT_EQUAL(kGetState, p.data()[0]);
  // two frames back to back
  std::vector<uint8_t> two = frame(kRpc, {kGetInfo, 0});
  std::vector<uint8_t> f2 = frame(kRpc, {kGetNetworks, 0});
  two.insert(two.end(), f2.begin(), f2.end());
  int frames = 0;
  for (uint8_t b : two)
    if (p.feed(b) == Parser::kFrame) frames++;
  TEST_ASSERT_EQUAL(2, frames);
  TEST_ASSERT_EQUAL(kGetNetworks, p.data()[0]);
}

void test_bad_checksum() {
  Parser p;
  std::vector<uint8_t> f = frame(kRpc, {kGetState, 0});
  f[f.size() - 2] ^= 0x55;  // checksum byte (before '\n')
  TEST_ASSERT_EQUAL(Parser::kBadChecksum, feedAll(p, f));
  TEST_ASSERT_FALSE(p.partial());
}

void test_wrong_version_ignored() {
  Parser p;
  std::vector<uint8_t> f = frame(kRpc, {kGetState, 0});
  f[6] = 2;
  TEST_ASSERT_EQUAL(Parser::kNone, feedAll(p, f));
}

void test_rpc_result_layout() {
  std::vector<uint8_t> f = rpcResult(kWifiSettings, {"http://10.0.0.5"});
  // header 9 bytes: ... type 04, length = 2 + 1 + 15
  TEST_ASSERT_EQUAL(kRpcResult, f[7]);
  TEST_ASSERT_EQUAL(18, f[8]);
  TEST_ASSERT_EQUAL(kWifiSettings, f[9]);
  TEST_ASSERT_EQUAL(16, f[10]);
  TEST_ASSERT_EQUAL(15, f[11]);
  TEST_ASSERT_EQUAL('h', f[12]);
  TEST_ASSERT_EQUAL('\n', f.back());
  // round trip through the parser
  Parser p;
  TEST_ASSERT_EQUAL(Parser::kFrame, feedAll(p, f));
  TEST_ASSERT_EQUAL(18, p.length());
  // empty result (end of the network list)
  std::vector<uint8_t> e = rpcResult(kGetNetworks, {});
  TEST_ASSERT_EQUAL(2, e[8]);
  TEST_ASSERT_EQUAL(0, e[10]);
}

void test_rpc_result_drops_what_does_not_fit() {
  std::string big(200, 'x');
  std::vector<uint8_t> f = rpcResult(kGetInfo, {big, big});
  TEST_ASSERT_EQUAL(2 + 1 + 200, f[8]);
}

int runTests() {
  UNITY_BEGIN();
  RUN_TEST(test_state_frame_bytes);
  RUN_TEST(test_parse_wifi_settings);
  RUN_TEST(test_open_network_empty_password);
  RUN_TEST(test_bad_rpc_rejected);
  RUN_TEST(test_skips_noise_and_splits);
  RUN_TEST(test_bad_checksum);
  RUN_TEST(test_wrong_version_ignored);
  RUN_TEST(test_rpc_result_layout);
  RUN_TEST(test_rpc_result_drops_what_does_not_fit);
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
