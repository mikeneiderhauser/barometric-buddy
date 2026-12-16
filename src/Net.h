#pragma once
#include <Arduino.h>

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
void applyTimezone();
}  // namespace Net
