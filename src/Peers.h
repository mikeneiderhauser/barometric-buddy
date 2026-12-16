#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

// Other Barometric Buddies on the same network (independent units, no master), after net2rf-led's
// peers: each unit broadcasts a small JSON heartbeat with its live readings on UDP every 30 s (and a
// "hello" when Wi-Fi comes up, which peers answer right away). A peer is online while heard within
// 90 s and forgotten after 10 min. Units also advertise _barobuddy._tcp over mDNS for other tools.
namespace Peers {
constexpr uint16_t PORT = 42424;
void begin();
void loop();                    // main loop: heartbeats, expiry
void json(JsonArray out);       // this unit first ("self": true), then peers
size_t onlineCount();
}  // namespace Peers
