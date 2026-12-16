#pragma once
#include <Arduino.h>

// Supported sensor setups (Settings > Device > Sensor type):
//   "auto"          detect what's on the bus (default)
//   "bme280"        Bosch BME280: pressure + temperature + humidity
//   "aht20_bmp280"  AHT20 + BMP280 combo board: AHT20 temp/humidity, BMP280 pressure
//   "bmp280"        BMP280 alone: pressure + temperature, no humidity
// BME280 and BMP280 share I2C addresses (0x76/0x77); they're told apart by chip ID
// (0x60 = BME280, 0x58 = BMP280), which also catches BMP280s sold as BME280s.
namespace Sensors {
bool begin(int sda, int scl, const String& type);
// Raw readings (no user offsets). pressure in mbar. NAN if unavailable.
bool read(float& pressureMbar, float& tempC, float& humidity);
bool ok();
String describe();   // e.g. "BME280 @0x76" or "AHT20 + BMP280 @0x77"
String warning();    // non-empty when the hardware doesn't match the chosen type
}  // namespace Sensors
