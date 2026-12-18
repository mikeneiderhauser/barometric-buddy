#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

#include <vector>

// Wi-Fi station + fallback setup access point with captive portal.
//  - No Wi-Fi saved: AP "BarometricBuddy-xxxxxx" at http://192.168.4.1
//  - Saved Wi-Fi unreachable for 30 s: AP comes up alongside, STA keeps retrying
namespace Net {
void begin();
void loop();
bool staConnected();
// Connected and DNS primed (see Net.cpp primeDns): tasks that open outgoing connections wait for this.
bool ready();
bool apActive();
String ip();
// "dhcp", "static", or why a configured static IP isn't in use: "dhcp (static IP invalid)" /
// "dhcp (static IP failed)" (name lookups failed with it; retried at the next restart)
const char* ipMode();
String hostname();
String apSsid();
void applyTimezone();
// A unit that isn't set up also answers to barobuddy.local, so it's easy to find after joining Wi-Fi.
// Call when settings are saved from the home network (not the setup AP): ends that name.
void markSetupDone();  // time zone + NTP servers from cfg (call after a settings change)
// Wi-Fi scan, run from the main loop; results are cached for the web UI.
void requestScan();
bool scanBusy();
// {"scanning":bool,"age":seconds or -1,"networks":[{"ssid","rssi","open"}]} strongest first
void scanJson(JsonDocument& d);
// Access points from the last scan for Wi-Fi geolocation (BSSID + RSSI, strongest first, "_nomap"
// networks left out). Returns the scan's age in ms, or UINT32_MAX if there has been no scan.
struct GeoAp {
  char mac[18];
  int8_t rssi;
};
uint32_t geoAps(std::vector<GeoAp>& out);
// Improv (USB Wi-Fi setup): switch the station to these credentials now, without saving them.
// staConnected() then tells when it joined. Call again with the old ones (or forgetWifi) to go back.
void useWifi(const String& ssid, const String& pass);
void forgetWifi();  // no network: the setup AP stays up
String wifiSsid();  // network the station uses (or tries)
}  // namespace Net
