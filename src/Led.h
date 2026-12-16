#pragma once
#include <Arduino.h>

// Onboard status LED: device state (setup AP, Wi-Fi, sensor, OTA) and, optionally, alert state
// (approaching / active). Runs in its own low-priority task so blocking work in the main loop
// (MQTT connect, flash writes) doesn't stall the patterns.
namespace Led {
void begin();
// Pins that are safe to drive on this chip (not flash/PSRAM, UART0, USB, strapping, I2C or BOOT).
// -1 (no LED) is allowed.
bool pinAllowed(int pin);
// Current pattern, for the System page: "off", "alert (falling)", "setup AP", ...
const char* stateName();
}  // namespace Led
