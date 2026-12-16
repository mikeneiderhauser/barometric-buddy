#pragma once
#include <Arduino.h>

#include "Notify.h"

// Home Assistant integration over MQTT (needs an MQTT broker, e.g. the Mosquitto add-on).
// Uses MQTT discovery, so the device and its entities appear in HA automatically.
namespace MqttHA {
void begin();
void loop();                   // call from the main loop only
void publishState();           // publish the latest readings (main loop)
void queueEvent(const AlertEvent& ev);  // thread-safe
void reconfigure();            // re-read settings, reconnect, re-announce
bool connected();
String status();
}  // namespace MqttHA
