#include "Improv.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>

#include <string>

#include "Config.h"
#include "ImprovProto.h"
#include "Net.h"
#include "Shared.h"

using namespace improv;

namespace {
const uint32_t CONNECT_TIMEOUT_MS = 25000;
const uint32_t SCAN_WAIT_MS = 15000;

Parser parser;
uint32_t lastByteMs = 0;
bool trying = false;
uint32_t tryStart = 0;
String newSsid, newPass, oldSsid, oldPass;
bool scanPending = false;
uint32_t scanAsked = 0;

void send(const std::vector<uint8_t>& f) { Serial.write(f.data(), f.size()); }

std::string url() { return std::string("http://") + WiFi.localIP().toString().c_str(); }

bool provisioned() {
  bool saved;
  {
    Lock l(cfgMutex);
    saved = cfg.wifiSsid.length() > 0;
  }
  return saved && Net::staConnected();
}

void sendState() {
  if (trying) {
    send(stateFrame(kProvisioning));
  } else if (provisioned()) {
    send(stateFrame(kProvisioned));
    send(rpcResult(kGetState, {url()}));
  } else {
    send(stateFrame(kReady));
  }
}

void sendInfo() {
  String name;
  {
    Lock l(cfgMutex);
    name = cfg.deviceName;
  }
  send(rpcResult(kGetInfo, {PRODUCT_NAME, FW_VERSION, ESP.getChipModel(), name.c_str()}));
}

void sendNetworks() {
  JsonDocument d;
  Net::scanJson(d);
  for (JsonObjectConst n : d["networks"].as<JsonArrayConst>()) {
    const char* s = n["ssid"] | "";
    if (!*s) continue;
    bool open = n["open"] | false;
    send(rpcResult(kGetNetworks, {s, std::to_string((int)(n["rssi"] | 0)), open ? "NO" : "YES"}));
  }
  send(rpcResult(kGetNetworks, {}));  // end of the list
}

void startTry(const std::string& s, const std::string& p) {
  if (!trying) {
    Lock l(cfgMutex);
    oldSsid = cfg.wifiSsid;
    oldPass = cfg.wifiPass;
  }
  newSsid = s.c_str();
  newPass = p.c_str();
  trying = true;
  tryStart = millis();
  Serial.printf("[improv] Wi-Fi settings received for '%s'\n", newSsid.c_str());
  send(stateFrame(kProvisioning));
  Net::useWifi(newSsid, newPass);
}

void checkTry() {
  if (!trying) return;
  // Net::ready() turns true only once Net has set up a connection made after useWifi (it clears it there)
  if (Net::ready() && WiFi.SSID() == newSsid) {
    trying = false;
    {
      Lock l(cfgMutex);
      cfg.wifiSsid = newSsid;
      cfg.wifiPass = newPass;
    }
    bool ok = ConfigStore::save();
    Serial.printf("[improv] joined '%s', %s\n", newSsid.c_str(), ok ? "saved" : "SAVE FAILED");
    send(stateFrame(kProvisioned));
    send(rpcResult(kWifiSettings, {url()}));
    return;
  }
  if (millis() - tryStart > CONNECT_TIMEOUT_MS) {
    trying = false;
    Serial.printf("[improv] could not join '%s'\n", newSsid.c_str());
    if (oldSsid.length()) Net::useWifi(oldSsid, oldPass);
    else Net::forgetWifi();
    send(errorFrame(kUnableToConnect));
    sendState();
  }
}

void handle() {
  if (parser.type() != kRpc) return;
  Rpc r;
  if (!parseRpc(parser.data(), parser.length(), r)) {
    send(errorFrame(kInvalidRpc));
    return;
  }
  switch (r.cmd) {
    case kWifiSettings:
      startTry(r.args[0], r.args[1]);
      break;
    case kGetState:
      sendState();
      break;
    case kGetInfo:
      sendInfo();
      break;
    case kGetNetworks: {
      JsonDocument d;
      Net::scanJson(d);
      int age = d["age"] | -1;
      if (age >= 0 && age < 60 && !Net::scanBusy()) {
        sendNetworks();
      } else {
        Net::requestScan();
        scanPending = true;
        scanAsked = millis();
      }
      break;
    }
    default:
      send(errorFrame(kUnknownRpc));
  }
}
}  // namespace

namespace Improv {
void loop() {
  while (Serial.available() > 0) {
    int c = Serial.read();
    if (c < 0) break;
    lastByteMs = millis();
    Parser::Result res = parser.feed((uint8_t)c);
    if (res == Parser::kFrame) handle();
    else if (res == Parser::kBadChecksum) send(errorFrame(kInvalidRpc));
  }
  if (parser.partial() && millis() - lastByteMs > 1000) parser.reset();
  if (scanPending && (!Net::scanBusy() || millis() - scanAsked > SCAN_WAIT_MS)) {
    scanPending = false;
    sendNetworks();
  }
  checkTry();
}
}  // namespace Improv
