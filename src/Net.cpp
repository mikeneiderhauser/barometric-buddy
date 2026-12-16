#include "Net.h"

#include <DNSServer.h>
#include <ESPmDNS.h>
#include <WiFi.h>

#include "Config.h"
#include "Shared.h"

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

void startAP() {
  if (apOn) return;
  WiFi.mode(haveSsid ? WIFI_AP_STA : WIFI_AP);
  WiFi.softAPConfig(AP_IP, AP_IP, IPAddress(255, 255, 255, 0));
  WiFi.softAP(Net::apSsid().c_str());
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.start(53, "*", AP_IP);
  apOn = true;
  Serial.printf("[net] setup AP '%s' at http://192.168.4.1\n", Net::apSsid().c_str());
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

void applyTimezone() {
  String tz;
  {
    Lock l(cfgMutex);
    tz = cfg.tz;
  }
  setenv("TZ", tz.c_str(), 1);
  tzset();
}

void begin() {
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

  String tz;
  {
    Lock l(cfgMutex);
    tz = cfg.tz;
  }
  configTzTime(tz.c_str(), "pool.ntp.org", "time.google.com", "time.nist.gov");
}

void loop() {
  if (apOn) dns.processNextRequest();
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
