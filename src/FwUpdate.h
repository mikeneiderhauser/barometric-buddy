#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

// Firmware update check: once a day (cfg.updCheck) the unit asks GitHub for the latest release of
// UPDATE_REPO, compares its tag with FW_VERSION (Version.h) and, for a newer one, sends one system
// message per release and shows it in the UI. Installing is a button: the unit downloads
// barobuddy-<FW_ENV>.bin from the release over HTTPS (server checked against the IDF CA bundle, or
// pinned roots in update_ca.h on the classic ESP32: UPDATE_PINNED_CA)
// and restarts. Network work runs in a short-lived task.
namespace FwUpdate {
void begin();
void loop();                 // main loop
void requestCheck();         // web UI "Check now"
bool requestInstall(String& err);  // web UI "Install"; false (with a reason) if there's nothing to install
bool busy();                 // a check or an install is running
bool installing();
void statusJson(JsonObject o);
}  // namespace FwUpdate
