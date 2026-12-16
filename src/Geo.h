#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

// Location from nearby Wi-Fi access points (BeaconDB, free, no key), then ground elevation for the
// sea-level pressure (Open-Meteo). With a location it also fetches Open-Meteo's current model pressure
// every 30 min, for a sanity check against the sensor. Runs once after Wi-Fi connects, weekly, and on request; off with
// cfg.geo. BeaconDB sees the nearby access points' BSSIDs and the device's public IP.
namespace Geo {
void begin();
void loop();            // main loop
void requestLookup();   // from the web UI
void statusJson(JsonObject o);
void forget();          // factory reset: drop the saved location
}  // namespace Geo
