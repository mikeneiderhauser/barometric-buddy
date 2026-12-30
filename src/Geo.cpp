#include "Geo.h"

#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFiClientSecure.h>

#include <vector>

#include "Config.h"
#include "Net.h"
#include "Shared.h"

namespace {
constexpr const char* GEO_URL = "https://api.beacondb.net/v1/geolocate";
constexpr const char* ELEV_URL = "https://api.open-meteo.com/v1/elevation";
constexpr uint32_t RETRY_MS = 15UL * 60 * 1000;            // after a failure
constexpr uint32_t REFRESH_MS = 7UL * 24 * 60 * 60 * 1000;  // weekly
constexpr float MAX_ACC_FOR_ELEV = 2000;                     // m; coarser fixes don't set altitude
constexpr const char* WX_URL = "https://api.open-meteo.com/v1/forecast";
constexpr uint32_t WX_EVERY_MS = 30UL * 60 * 1000;            // weather-model comparison, every 30 min
constexpr uint32_t WX_EVERY_NO_PSRAM_MS = 3UL * 60 * 60 * 1000;  // every 3 h without PSRAM (heap)

SemaphoreHandle_t mtx = nullptr;
float lat = NAN, lon = NAN, acc = NAN, elev = NAN;
uint32_t fixEpoch = 0;          // when the location was found (UTC), 0 = never
// Open-Meteo's current model values at the location, to compare against the sensor
float wxMsl = NAN, wxSurface = NAN, wxTemp = NAN;
uint32_t wxEpoch = 0;
uint32_t wxLastTryMs = 0;
String status = "not run yet";

volatile bool requested = false;
volatile bool running = false;
uint32_t wifiUpMs = 0;
uint32_t lastTryMs = 0;
bool lastOk = false;
bool scanAsked = false;

void setStatus(const String& s) {
  Lock l(mtx);
  status = s;
}

int httpsRequest(const String& url, const String* body, String& resp) {
  Lock tls(tlsMutex);  // one TLS connection at a time
  WiFiClientSecure client;
  client.setInsecure();  // public data both ways; same trade-off as ntfy
  HTTPClient http;
  if (!http.begin(client, url)) return -1;
  http.setTimeout(10000);
  http.setUserAgent("BarometricBuddy/" FW_VERSION);
  int code;
  if (body) {
    http.addHeader("Content-Type", "application/json");
    code = http.POST(*body);
  } else {
    code = http.GET();
  }
  if (code > 0) resp = http.getString();
  http.end();
  return code;
}

void save() {
  Preferences p;
  if (!p.begin("geo", false)) return;
  Lock l(mtx);
  p.putFloat("lat", lat);
  p.putFloat("lon", lon);
  p.putFloat("acc", acc);
  p.putFloat("elev", elev);
  p.putUInt("t", fixEpoch);
  p.end();
}

void load() {
  Preferences p;
  if (!p.begin("geo", false)) return;  // read-write: creates the namespace on first boot
  if (p.isKey("t")) {  // skip the reads (and the core's NOT_FOUND log lines) before the first lookup
    lat = p.getFloat("lat", NAN);
    lon = p.getFloat("lon", NAN);
    acc = p.getFloat("acc", NAN);
    elev = p.getFloat("elev", NAN);
    fixEpoch = p.getUInt("t", 0);
  }
  p.end();
  if (fixEpoch) status = "saved result";
}

// Current sea-level and surface pressure from the Open-Meteo model at our location.
void fetchWx() {
  float la, lo;
  {
    Lock l(mtx);
    la = lat;
    lo = lon;
  }
  char url[192];
  snprintf(url, sizeof(url), "%s?latitude=%.4f&longitude=%.4f&current=pressure_msl,surface_pressure,temperature_2m",
           WX_URL, la, lo);
  String resp;
  int code = httpsRequest(url, nullptr, resp);
  JsonDocument d;
  if (code == 200 && !deserializeJson(d, resp) && d["current"]["pressure_msl"].is<float>()) {
    Lock l(mtx);
    wxMsl = d["current"]["pressure_msl"];
    wxSurface = d["current"]["surface_pressure"] | NAN;
    wxTemp = d["current"]["temperature_2m"] | NAN;
    wxEpoch = timeValid() ? nowEpoch() : 0;
  } else {
    Serial.printf("[geo] Open-Meteo current weather failed: code %d\n", code);
  }
}

// The work is in its own function: vTaskDelete never returns, so locals still in scope there (Strings,
// JsonDocuments) are never destroyed and leak their heap on every run.
void wxTask(void*) {
  fetchWx();
  running = false;
  vTaskDelete(nullptr);
}

// Uses the access points copied by loop(); deletes them.
void lookupTask(void* arg) {
  auto* aps = static_cast<std::vector<Net::GeoAp>*>(arg);
  bool ok = false;
  {
    JsonDocument req;
    req["considerIp"] = false;  // Wi-Fi first; an IP guess is only used if Wi-Fi isn't known
    JsonArray arr = req["wifiAccessPoints"].to<JsonArray>();
    for (const Net::GeoAp& a : *aps) {
      JsonObject o = arr.add<JsonObject>();
      o["macAddress"] = a.mac;
      o["signalStrength"] = a.rssi;
    }
    String body, resp;
    serializeJson(req, body);
    int code = httpsRequest(GEO_URL, &body, resp);
    bool byIp = false;
    if (code == 404) {
      // These access points aren't in BeaconDB yet: fall back to the public IP (city level). Shown,
      // but too coarse to set the altitude (accuracy check below).
      req["considerIp"] = true;
      body = "";
      serializeJson(req, body);
      resp = "";
      code = httpsRequest(GEO_URL, &body, resp);
      byIp = true;
    }
    JsonDocument d;
    if (code == 200 && !deserializeJson(d, resp) && d["location"]["lat"].is<float>()) {
      float la = d["location"]["lat"], lo = d["location"]["lng"], ac = d["accuracy"] | NAN;
      float el = NAN;
      String eresp;
      char url[128];
      snprintf(url, sizeof(url), "%s?latitude=%.5f&longitude=%.5f", ELEV_URL, la, lo);
      JsonDocument e;
      if (httpsRequest(url, nullptr, eresp) == 200 && !deserializeJson(e, eresp) && e["elevation"][0].is<float>())
        el = e["elevation"][0];
      {
        Lock l(mtx);
        lat = la;
        lon = lo;
        acc = ac;
        elev = el;
        fixEpoch = timeValid() ? nowEpoch() : 0;
        status = byIp ? "approximate (from IP address; nearby Wi-Fi isn't in BeaconDB yet)"
                      : isnan(el) ? "located; elevation lookup failed" : "ok";
      }
      ok = true;
      Serial.printf("[geo] %.4f, %.4f (+/-%.0f m), elevation %.0f m\n", la, lo, ac, el);
      save();

      // Altitude from the ground elevation, if the user hasn't typed one in
      bool changed = false;
      if (!byIp && !isnan(el) && !isnan(ac) && ac <= MAX_ACC_FOR_ELEV) {
        Lock l(cfgMutex);
        if (cfg.altAuto && fabsf(cfg.altitudeM - el) >= 1) {
          cfg.altitudeM = roundf(el);
          changed = true;
        }
      }
      if (changed) {
        ConfigStore::save();
        Serial.printf("[geo] altitude set to %.0f m\n", roundf(el));
      }
    } else if (code == 404) {
      setStatus("not found: nearby Wi-Fi isn't in BeaconDB yet");
    } else {
      setStatus(code < 0 ? "request failed (" + HTTPClient::errorToString(code) + ")" : "HTTP " + String(code));
    }
    if (!ok) Serial.printf("[geo] lookup failed: code %d\n", code);
  }
  delete aps;
  lastOk = ok;
  running = false;
  vTaskDelete(nullptr);
}
}  // namespace

namespace Geo {

void begin() {
  mtx = xSemaphoreCreateMutex();
  load();
}

void requestLookup() { requested = true; }

void loop() {
  if (running) return;
  if (!cfg.geo || !Net::ready()) {
    wifiUpMs = 0;
    scanAsked = false;
    return;
  }
  if (!wifiUpMs) wifiUpMs = millis();
  uint32_t now = millis();

  // Weather-model comparison: needs a location (an IP-level one is fine for weather)
  bool haveLoc;
  {
    Lock l(mtx);
    haveLoc = !isnan(lat);
  }
  if (haveLoc && !requested && now - wifiUpMs > 40000 && (!wxLastTryMs || now - wxLastTryMs > (psramFound() ? WX_EVERY_MS : WX_EVERY_NO_PSRAM_MS))) {
    wxLastTryMs = now;
    running = true;
    if (xTaskCreatePinnedToCore(wxTask, "wx", 8192, nullptr, 1, nullptr, 0) != pdPASS) running = false;
    return;
  }

  bool due = requested;
  if (!due && now - wifiUpMs > 20000) {  // let the "Started" message and NTP go first
    if (!lastTryMs) due = true;
    else due = now - lastTryMs > (lastOk ? REFRESH_MS : RETRY_MS);
  }
  if (!due) return;

  // Needs a recent scan with BSSIDs; ask for one and come back when it's done
  std::vector<Net::GeoAp> aps;
  uint32_t age = Net::geoAps(aps);
  if (age > 60000 || (scanAsked && Net::scanBusy())) {
    if (!scanAsked) {
      Net::requestScan();
      scanAsked = true;
      setStatus("scanning");
    } else if (!Net::scanBusy()) {  // the scan failed: retry later
      scanAsked = false;
      requested = false;
      lastTryMs = now;
      lastOk = false;
      setStatus("Wi-Fi scan failed");
    }
    return;
  }
  scanAsked = false;
  requested = false;
  lastTryMs = now;
  if (aps.size() < 2) {
    lastOk = false;
    setStatus("need at least 2 nearby access points");
    return;
  }
  setStatus("looking up");
  running = true;
  auto* arg = new std::vector<Net::GeoAp>(std::move(aps));
  if (xTaskCreatePinnedToCore(lookupTask, "geo", 8192, arg, 1, nullptr, 0) != pdPASS) {
    delete arg;
    running = false;
    setStatus("could not start lookup");
  }
}

void forget() {
  Preferences p;
  if (p.begin("geo", false)) {
    p.clear();
    p.end();
  }
  Lock l(mtx);
  lat = lon = acc = elev = NAN;
  fixEpoch = 0;
  wxMsl = wxSurface = wxTemp = NAN;
  wxEpoch = 0;
  status = "not run yet";
}

void statusJson(JsonObject o) {
  Lock l(mtx);
  o["status"] = status;
  if (!isnan(lat)) {
    o["lat"] = serialized(String(lat, 5));
    o["lon"] = serialized(String(lon, 5));
  }
  if (!isnan(acc)) o["acc"] = (int)acc;
  if (!isnan(elev)) o["elev"] = (int)roundf(elev);
  if (fixEpoch) o["t"] = fixEpoch;
  if (!isnan(wxMsl)) {
    JsonObject w = o["wx"].to<JsonObject>();
    w["msl"] = serialized(String(wxMsl, 1));
    if (!isnan(wxSurface)) w["surface"] = serialized(String(wxSurface, 1));
    if (!isnan(wxTemp)) w["temp"] = serialized(String(wxTemp, 1));
    if (wxEpoch) w["t"] = wxEpoch;
  }
}

}  // namespace Geo
