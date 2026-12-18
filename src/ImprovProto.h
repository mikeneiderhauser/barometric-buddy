#pragma once
// Improv Wi-Fi serial protocol (https://www.improv-wifi.com/serial/): frame parsing and building.
// The browser flasher (ESP Web Tools) and tools/improv.py use it to set Wi-Fi over USB right after an
// install. Plain C++ so test/test_improv can run it natively; Improv.cpp does the device side.
//
// Frame: "IMPROV" | version 1 | type | length | data[length] | checksum (low byte of the sum of all
// bytes before it). Frames we send end with '\n' as well, like ESPHome's, so they don't run into log lines.
#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

namespace improv {

enum Type : uint8_t { kCurrentState = 0x01, kErrorState = 0x02, kRpc = 0x03, kRpcResult = 0x04 };
enum State : uint8_t { kReady = 0x02, kProvisioning = 0x03, kProvisioned = 0x04 };
enum Error : uint8_t {
  kNoError = 0x00,
  kInvalidRpc = 0x01,
  kUnknownRpc = 0x02,
  kUnableToConnect = 0x03,
  kUnknownError = 0xFF
};
enum Cmd : uint8_t { kWifiSettings = 0x01, kGetState = 0x02, kGetInfo = 0x03, kGetNetworks = 0x04 };

static const uint8_t kHeader[6] = {'I', 'M', 'P', 'R', 'O', 'V'};
static const uint8_t kVersion = 1;
static const size_t kMaxData = 255;

// Takes received bytes one at a time. Anything that isn't a frame (a newline, stray text) is skipped.
class Parser {
 public:
  enum Result { kNone, kFrame, kBadChecksum };

  Result feed(uint8_t b) {
    if (n_ < 6) {
      if (b == kHeader[n_]) {
        buf_[n_++] = b;
      } else {
        n_ = 0;
        if (b == kHeader[0]) buf_[n_++] = b;
      }
      return kNone;
    }
    if (n_ == 6 && b != kVersion) {
      n_ = 0;
      return kNone;
    }
    buf_[n_++] = b;
    if (n_ < 9) return kNone;
    size_t len = buf_[8];
    if (n_ < 9 + len + 1) return kNone;
    uint8_t sum = 0;
    for (size_t i = 0; i < 9 + len; i++) sum += buf_[i];
    n_ = 0;
    if (sum != b) return kBadChecksum;
    type_ = buf_[7];
    len_ = (uint8_t)len;
    return kFrame;
  }
  void reset() { n_ = 0; }
  bool partial() const { return n_ > 0; }
  // Valid after feed() returned kFrame
  uint8_t type() const { return type_; }
  const uint8_t* data() const { return buf_ + 9; }
  uint8_t length() const { return len_; }

 private:
  uint8_t buf_[9 + kMaxData + 1];
  size_t n_ = 0;
  uint8_t type_ = 0, len_ = 0;
};

struct Rpc {
  uint8_t cmd = 0;
  std::vector<std::string> args;  // Wi-Fi settings: ssid, password
};

// RPC data: command | length | payload. Wi-Fi settings carry two length-prefixed strings.
inline bool parseRpc(const uint8_t* d, size_t len, Rpc& out) {
  out.args.clear();
  if (len < 2) return false;
  out.cmd = d[0];
  size_t end = 2 + (size_t)d[1];
  if (end > len) return false;
  if (out.cmd == kWifiSettings) {
    size_t i = 2;
    for (int k = 0; k < 2; k++) {
      if (i >= end) return false;
      size_t l = d[i++];
      if (i + l > end) return false;
      out.args.emplace_back((const char*)d + i, l);
      i += l;
    }
    if (out.args[0].empty() || out.args[0].size() > 32 || out.args[1].size() > 63) return false;
  }
  return true;
}

inline std::vector<uint8_t> frame(uint8_t type, const std::vector<uint8_t>& data) {
  std::vector<uint8_t> f(kHeader, kHeader + 6);
  f.push_back(kVersion);
  f.push_back(type);
  f.push_back((uint8_t)data.size());
  f.insert(f.end(), data.begin(), data.end());
  uint8_t sum = 0;
  for (uint8_t b : f) sum += b;
  f.push_back(sum);
  f.push_back('\n');
  return f;
}

inline std::vector<uint8_t> stateFrame(uint8_t state) { return frame(kCurrentState, {state}); }
inline std::vector<uint8_t> errorFrame(uint8_t error) { return frame(kErrorState, {error}); }

// RPC result: command | length | length-prefixed strings. Strings that don't fit the frame are dropped.
inline std::vector<uint8_t> rpcResult(uint8_t cmd, const std::vector<std::string>& strs) {
  std::vector<uint8_t> d{cmd, 0};
  for (const std::string& s : strs) {
    size_t l = s.size();
    if (d.size() + 1 + l > kMaxData) break;
    d.push_back((uint8_t)l);
    d.insert(d.end(), s.begin(), s.end());
  }
  d[1] = (uint8_t)(d.size() - 2);
  return frame(kRpcResult, d);
}

}  // namespace improv
