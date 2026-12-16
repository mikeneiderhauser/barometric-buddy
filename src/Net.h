#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

// Wi-Fi station + fallback setup access point with captive portal.
//  - No Wi-Fi saved: AP "PressureMon-xxxxxx" at http://192.168.4.1
//  - Saved Wi-Fi unreachable for 30 s: AP comes up alongside, STA keeps retrying
namespace Net {
void begin();
void loop();
bool staConnected();
bool apActive();
String ip();
String hostname();
String apSsid();
void applyTimezone();  // time zone + NTP servers from cfg (call after a settings change)
// Wi-Fi scan, run from the main loop; results are cached for the web UI.
void requestScan();
bool scanBusy();
// {"scanning":bool,"age":seconds or -1,"networks":[{"ssid","rssi","open"}]} strongest first
void scanJson(JsonDocument& d);
}  // namespace Net
