#include "Net.h"

#include <DNSServer.h>
#include <ESPmDNS.h>
#include <mdns.h>
#include <WiFi.h>
#include <esp_sntp.h>

#include "Config.h"
#include "Shared.h"

#include <algorithm>
#include <atomic>
#include <vector>

namespace {
DNSServer dns;
const IPAddress AP_IP(192, 168, 4, 1);
bool apOn = false;
bool mdnsOn = false;
bool onboardName = false;            // barobuddy.local currently advertised
volatile bool setupDoneNow = false;  // set by markSetupDone (web task), handled in loop

// barobuddy.local -> our IP while not set up (a delegated mDNS host; the main name stays barobuddy-<id>)
void updateOnboardName() {
  bool want;
  {
    Lock l(cfgMutex);
    want = !cfg.setupDone;
  }
  want = want && mdnsOn && WiFi.status() == WL_CONNECTED;
  if (onboardName) {
    mdns_delegate_hostname_remove(ONBOARD_HOST);
    onboardName = false;
  }
  if (!want) return;
  mdns_ip_addr_t addr = {};
  addr.addr.type = ESP_IPADDR_TYPE_V4;
  addr.addr.u_addr.ip4.addr = (uint32_t)WiFi.localIP();
  onboardName = mdns_delegate_hostname_add(ONBOARD_HOST, &addr) == ESP_OK;
  if (onboardName) Serial.println("[net] also answering as " ONBOARD_HOST ".local until setup is saved");
}
bool haveSsid = false;

// Static IP (cfg.ipStatic). Applied to the station interface after WiFi.mode, before WiFi.begin.
enum class IpMode { Dhcp, Static, StaticInvalid, StaticFailed };
IpMode ipState = IpMode::Dhcp;

void applyIpConfig() {
  bool on;
  String a, g, m, d1, d2;
  {
    Lock l(cfgMutex);
    on = cfg.ipStatic;
    a = cfg.ipAddr;
    g = cfg.ipGw;
    m = cfg.ipMask;
    d1 = cfg.ipDns1;
    d2 = cfg.ipDns2;
  }
  if (!on) return;
  IPAddress ip, gw, mask, dns1, dns2((uint32_t)0);
  bool ok = ip.fromString(a) && gw.fromString(g) && mask.fromString(m) && (uint32_t)ip != 0 &&
            (uint32_t)gw != 0 && (d1.isEmpty() || dns1.fromString(d1)) && (d2.isEmpty() || dns2.fromString(d2));
  if (ok && d1.isEmpty()) dns1 = gw;  // most home routers answer DNS
  if (ok) ok = WiFi.config(ip, gw, mask, dns1, dns2);
  ipState = ok ? IpMode::Static : IpMode::StaticInvalid;
  if (ok)
    Serial.printf("[net] static IP %s, gateway %s, mask %s, DNS %s\n", a.c_str(), g.c_str(), m.c_str(),
                  dns1.toString().c_str());
  else
    Serial.println("[net] static IP settings invalid, using DHCP");
}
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
std::vector<Net::GeoAp> geoList;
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
    std::vector<Net::GeoAp> aps;
    for (int i = 0; i < n; i++) {
      String s = WiFi.SSID(i);
      if (!s.endsWith("_nomap") && aps.size() < 20) {  // "_nomap": owner opted out of location services
        Net::GeoAp a;
        strlcpy(a.mac, WiFi.BSSIDstr(i).c_str(), sizeof(a.mac));
        a.rssi = (int8_t)WiFi.RSSI(i);
        aps.push_back(a);
      }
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
      std::sort(aps.begin(), aps.end(), [](const Net::GeoAp& a, const Net::GeoAp& b) { return a.rssi > b.rssi; });
      geoList.swap(aps);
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
  String pass;
  {
    Lock l(cfgMutex);
    pass = cfg.apPass;
  }
  WiFi.softAP(Net::apSsid().c_str(), pass.c_str());  // WPA2
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.start(53, "*", AP_IP);
  apOn = true;
  Serial.printf("[net] setup AP '%s' (WPA2) at http://192.168.4.1\n", Net::apSsid().c_str());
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

String apSsid() { return AP_PREFIX + deviceId; }
String hostname() { return host; }
bool apActive() { return apOn; }
bool staConnected() { return WiFi.status() == WL_CONNECTED; }

std::atomic<bool> netReady{false};
bool ready() { return netReady && staConnected(); }

const char* ipMode() {
  switch (ipState) {
    case IpMode::Static: return "static";
    case IpMode::StaticInvalid: return "dhcp (static IP invalid)";
    case IpMode::StaticFailed: return "dhcp (static IP failed)";
    default: return "dhcp";
  }
}

String ip() {
  if (staConnected()) return WiFi.localIP().toString();
  if (apOn) return AP_IP.toString();
  return "";
}

// configTzTime keeps the server name pointers, so the strings must stay alive (static).
String ntpPrimary;

// Works around an Arduino core bug. NetworkManager::hostByName calls dns_clear_cache() without the lwIP
// core lock on the first lookup after the IP state changes. That fires the callbacks of DNS lookups still
// in flight; SNTP's callback then queries its next server from the wrong task, and lwIP's thread-safety
// check aborts ("Required to lock TCPIP core functionality"). It crashed a unit right after an update.
// So SNTP only runs while connected, and on connecting the main loop makes that first lookup itself,
// with SNTP stopped, before any task resolves a name (they wait for Net::ready()).
// Returns false if a static IP was in use and the lookup failed with it: then it has switched to DHCP and
// reconnects (a wrong gateway, mask or DNS would otherwise leave the unit unreachable at someone's house).
bool primeDns() {
  esp_sntp_stop();
  IPAddress ip;
  bool ok = WiFi.hostByName(ntpPrimary.length() ? ntpPrimary.c_str() : "pool.ntp.org", ip) == 1;
  if (!ok && ipState == IpMode::Static) {
    Serial.println("[net] name lookup failed with the static IP, switching to DHCP until restart");
    ipState = IpMode::StaticFailed;
    WiFi.config(IPAddress((uint32_t)0), IPAddress((uint32_t)0), IPAddress((uint32_t)0));
    WiFi.disconnect();
    WiFi.begin(ssid.c_str(), pw.c_str());
    return false;
  }
  netReady = true;
  applyTimezone();  // starts SNTP
  return true;
}

void applyTimezone() {
  String tz;
  {
    Lock l(cfgMutex);
    tz = cfg.tz;
    ntpPrimary = cfg.ntpServer;
  }
  if (!netReady) {  // SNTP starts once the network is primed (primeDns); until then only the zone
    setenv("TZ", tz.c_str(), 1);
    tzset();
    return;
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

void markSetupDone() {
  {
    Lock l(cfgMutex);
    if (cfg.setupDone) return;
    cfg.setupDone = true;
  }
  setupDoneNow = true;
}

uint32_t geoAps(std::vector<GeoAp>& out) {
  Lock l(scanMutex);
  out = geoList;
  return lastScanDoneMs ? millis() - lastScanDoneMs : UINT32_MAX;
}

void useWifi(const String& s, const String& p) {
  ssid = s;
  pw = p;
  haveSsid = true;
  netReady = false;  // primeDns runs again on the new connection
  connectedSince = 0;
  disconnectedSince = millis();
  lastRetry = millis();
  WiFi.disconnect(false, false, 1000);  // wait for the old link to drop, so it isn't taken for the new one
  if (!apOn) WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid.c_str(), pw.c_str());
  Serial.printf("[net] trying '%s'\n", ssid.c_str());
}

void forgetWifi() {
  ssid = "";
  pw = "";
  haveSsid = false;
  netReady = false;
  connectedSince = 0;
  WiFi.disconnect();
  if (!apOn) startAP();
}

String wifiSsid() { return ssid; }

void begin() {
  scanMutex = xSemaphoreCreateMutex();
  host = HOST_PREFIX + deviceId;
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
    applyIpConfig();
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

  if (setupDoneNow) {
    setupDoneNow = false;
    updateOnboardName();
  }
  if (staConnected()) {
    if (!connectedSince) {
      connectedSince = millis();
      disconnectedSince = 0;
      WiFi.setAutoReconnect(true);
      Serial.printf("[net] connected, IP %s, RSSI %d\n", WiFi.localIP().toString().c_str(),
                    WiFi.RSSI());
      if (!primeDns()) {
        connectedSince = 0;  // reconnecting with DHCP
        return;
      }
      if (!mdnsOn && MDNS.begin(host.c_str())) {
        MDNS.addService("http", "tcp", 80);
        MDNS.addService("barobuddy", "tcp", 80);  // lets other tools find Barometric Buddies
        MDNS.addServiceTxt("barobuddy", "tcp", "id", deviceId.c_str());
        MDNS.addServiceTxt("barobuddy", "tcp", "fw", FW_VERSION);
        mdnsOn = true;
      }
      updateOnboardName();  // (re)points barobuddy.local at the current IP
    }
    // Drop the setup AP after 2 min of stable connection, if nobody is on it
    if (apOn && millis() - connectedSince > 120000 && WiFi.softAPgetStationNum() == 0) stopAP();
    return;
  }

  if (netReady) {
    netReady = false;
    esp_sntp_stop();  // restarted by primeDns on the next connect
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
