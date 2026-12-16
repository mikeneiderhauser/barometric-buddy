#include "Net.h"

#include <DNSServer.h>
#include <ESPmDNS.h>
#include <WiFi.h>

#include "Config.h"
#include "Shared.h"

#include <algorithm>
#include <vector>

namespace {
DNSServer dns;
const IPAddress AP_IP(192, 168, 4, 1);
bool apOn = false;
bool mdnsOn = false;
bool haveSsid = false;
uint32_t disconnectedSince = 0;
uint32_t connectedSince = 0;
uint32_t lastRetry = 0;
String host;
String ssid, pw;

// ---- Wi-Fi scan (main loop only; results cached under scanMutex) ----
struct ScanEntry {
  String ssid;
  int32_t rssi;
  bool open;
};
std::vector<ScanEntry> networks;
SemaphoreHandle_t scanMutex = nullptr;
volatile bool scanRequested = false;
volatile bool scanning = false;
uint32_t lastScanDoneMs = 0;   // 0 = never
uint32_t lastScanTryMs = 0;
uint8_t scanRetries = 0;

void scanLoop() {
  if (scanning) {
    int16_t n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    scanning = false;
    if (n < 0) {  // failed or timed out: try again shortly
      if (scanRetries++ < 3) scanRequested = true;
      Serial.println("[net] scan failed");
      return;
    }
    std::vector<ScanEntry> found;
    for (int i = 0; i < n; i++) {
      String s = WiFi.SSID(i);
      if (s.isEmpty()) continue;
      int32_t r = WiFi.RSSI(i);
      bool open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
      auto it = std::find_if(found.begin(), found.end(), [&](const ScanEntry& x) { return x.ssid == s; });
      if (it == found.end()) found.push_back({s, r, open});
      else if (r > it->rssi) it->rssi = r;  // same network on several APs: keep the strongest
    }
    WiFi.scanDelete();
    std::sort(found.begin(), found.end(), [](const ScanEntry& a, const ScanEntry& b) { return a.rssi > b.rssi; });
    {
      Lock l(scanMutex);
      networks.swap(found);
    }
    lastScanDoneMs = millis();
    if (!lastScanDoneMs) lastScanDoneMs = 1;
    scanRetries = 0;
    Serial.printf("[net] scan: %u networks\n", (unsigned)networks.size());
    return;
  }
  if (!scanRequested || millis() - lastScanTryMs < 2000) return;
  scanRequested = false;
  lastScanTryMs = millis();
  int16_t r = WiFi.scanNetworks(true);  // async; AP stays up (mode is AP+STA while the AP is on)
  if (r == WIFI_SCAN_RUNNING) {
    scanning = true;
  } else {
    Serial.printf("[net] scan start failed (%d)\n", r);
    if (scanRetries++ < 3) scanRequested = true;
  }
}

void startAP() {
  if (apOn) return;
  // Always AP+STA: scanning needs the station interface, and switching modes later drops phones off the AP
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAPConfig(AP_IP, AP_IP, IPAddress(255, 255, 255, 0));
  WiFi.softAP(Net::apSsid().c_str());
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.start(53, "*", AP_IP);
  apOn = true;
  Serial.printf("[net] setup AP '%s' at http://192.168.4.1\n", Net::apSsid().c_str());
  scanRequested = true;  // have the network list ready when someone opens the setup page
}

void stopAP() {
  if (!apOn) return;
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apOn = false;
  Serial.println("[net] setup AP off");
}
}  // namespace

namespace Net {

String apSsid() { return "PressureMon-" + deviceId; }
String hostname() { return host; }
bool apActive() { return apOn; }
bool staConnected() { return WiFi.status() == WL_CONNECTED; }

String ip() {
  if (staConnected()) return WiFi.localIP().toString();
  if (apOn) return AP_IP.toString();
  return "";
}

// configTzTime keeps the server name pointers, so the strings must stay alive (static).
String ntpPrimary;

void applyTimezone() {
  String tz;
  {
    Lock l(cfgMutex);
    tz = cfg.tz;
    ntpPrimary = cfg.ntpServer;
  }
  configTzTime(tz.c_str(), ntpPrimary.c_str(), "time.google.com", "time.nist.gov");
  Serial.printf("[net] NTP %s (fallbacks time.google.com, time.nist.gov), TZ %s\n", ntpPrimary.c_str(),
                tz.c_str());
}

void requestScan() {
  scanRetries = 0;
  scanRequested = true;
}

bool scanBusy() { return scanning || scanRequested; }

void scanJson(JsonDocument& d) {
  d["scanning"] = scanBusy();
  d["age"] = lastScanDoneMs ? (long)((millis() - lastScanDoneMs) / 1000) : -1L;
  JsonArray arr = d["networks"].to<JsonArray>();
  Lock l(scanMutex);
  for (const ScanEntry& n : networks) {
    JsonObject o = arr.add<JsonObject>();
    o["ssid"] = n.ssid;
    o["rssi"] = n.rssi;
    o["open"] = n.open;
  }
}

void begin() {
  scanMutex = xSemaphoreCreateMutex();
  host = "pressuremon-" + deviceId;
  {
    Lock l(cfgMutex);
    ssid = cfg.wifiSsid;
    pw = cfg.wifiPass;
  }
  haveSsid = ssid.length() > 0;

  WiFi.persistent(false);  // credentials live in our config file
  WiFi.setHostname(host.c_str());

  if (!haveSsid) {
    startAP();
  } else {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(ssid.c_str(), pw.c_str());
    lastRetry = millis();
    disconnectedSince = millis();
    Serial.printf("[net] connecting to '%s'\n", ssid.c_str());
  }

  applyTimezone();
}

void loop() {
  if (apOn) dns.processNextRequest();
  scanLoop();
  if (!haveSsid) return;

  if (staConnected()) {
    if (!connectedSince) {
      connectedSince = millis();
      disconnectedSince = 0;
      WiFi.setAutoReconnect(true);
      Serial.printf("[net] connected, IP %s, RSSI %d\n", WiFi.localIP().toString().c_str(),
                    WiFi.RSSI());
      if (!mdnsOn && MDNS.begin(host.c_str())) {
        MDNS.addService("http", "tcp", 80);
        mdnsOn = true;
      }
    }
    // Drop the setup AP after 2 min of stable connection, if nobody is on it
    if (apOn && millis() - connectedSince > 120000 && WiFi.softAPgetStationNum() == 0) stopAP();
    return;
  }

  connectedSince = 0;
  if (!disconnectedSince) disconnectedSince = millis();

  if (!apOn && millis() - disconnectedSince > 30000) {
    // Keep the portal usable: STA scanning disrupts the AP, so retry slowly by hand
    WiFi.setAutoReconnect(false);
    startAP();
  }
  if (apOn && millis() - lastRetry > 60000) {
    lastRetry = millis();
    WiFi.begin(ssid.c_str(), pw.c_str());
  }
}

}  // namespace Net
