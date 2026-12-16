#include "Sensors.h"

#include <Adafruit_AHTX0.h>
#include <Adafruit_BME280.h>
#include <Adafruit_BMP280.h>
#include <Wire.h>

namespace {
constexpr uint8_t AHT_ADDR = 0x38;
constexpr uint8_t CHIP_BME280 = 0x60;
constexpr uint8_t CHIP_BMP280 = 0x58;

Adafruit_AHTX0 aht;
Adafruit_BMP280 bmp(&Wire);
Adafruit_BME280 bme;

String wantedType = "auto";
bool useAht = false, useBmp = false, useBme = false;
uint8_t boschAddr = 0;
String warn;
uint32_t lastRetryMs = 0;
uint32_t lastAhtRetryMs = 0;
bool ahtExpected = false;  // AHT20 was started at detection; retry it if it drops out
uint8_t failCount = 0;

bool present(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

// Returns chip ID at 0xD0, or 0 if nothing answers.
uint8_t chipId(uint8_t addr) {
  if (!present(addr)) return 0;
  Wire.beginTransmission(addr);
  Wire.write(0xD0);
  if (Wire.endTransmission(false) != 0) return 0;
  if (Wire.requestFrom(addr, (uint8_t)1) != 1) return 0;
  return Wire.read();
}

bool startBme(uint8_t addr) {
  if (!bme.begin(addr, &Wire)) return false;
  bme.setSampling(Adafruit_BME280::MODE_NORMAL, Adafruit_BME280::SAMPLING_X2,
                  Adafruit_BME280::SAMPLING_X16, Adafruit_BME280::SAMPLING_X1,
                  Adafruit_BME280::FILTER_X16, Adafruit_BME280::STANDBY_MS_500);
  return true;
}

bool startBmp(uint8_t addr, uint8_t id) {
  if (!bmp.begin(addr, id)) return false;  // id: 0x58, or 0x56/0x57 on engineering samples
  // Heavy pressure oversampling + IIR filter: low noise, ideal for slow trends
  bmp.setSampling(Adafruit_BMP280::MODE_NORMAL, Adafruit_BMP280::SAMPLING_X2,
                  Adafruit_BMP280::SAMPLING_X16, Adafruit_BMP280::FILTER_X16,
                  Adafruit_BMP280::STANDBY_MS_500);
  return true;
}

void detectAndStart() {
  useAht = useBmp = useBme = false;
  boschAddr = 0;
  warn = "";

  uint8_t foundAddr = 0, foundId = 0;
  for (uint8_t a : {0x76, 0x77}) {
    uint8_t id = chipId(a);
    if (id == CHIP_BME280 || id == CHIP_BMP280 || id == 0x56 || id == 0x57) {
      foundAddr = a;
      foundId = id;
      break;
    }
  }
  bool ahtThere = present(AHT_ADDR);
  bool isBme = foundId == CHIP_BME280;
  bool isBmp = foundId && !isBme;

  const String& t = wantedType;
  if (t == "bme280") {
    if (isBme) useBme = startBme(foundAddr);
    else if (isBmp) warn = "Found a BMP280 (no humidity), not a BME280";
    else warn = "No BME280 found";
  } else if (t == "aht20_bmp280") {
    if (isBmp) useBmp = startBmp(foundAddr, foundId);
    else if (isBme) warn = "Found a BME280, not a BMP280";
    else warn = "No BMP280 found";
    if (ahtThere) useAht = aht.begin(&Wire);
    else warn += warn.length() ? "; no AHT20 found" : "No AHT20 found";
  } else if (t == "bmp280") {
    if (isBmp) useBmp = startBmp(foundAddr, foundId);
    else if (isBme) useBme = startBme(foundAddr);  // works as a superset
    else warn = "No BMP280 found";
  } else {  // auto
    if (isBme) useBme = startBme(foundAddr);
    else if (isBmp) useBmp = startBmp(foundAddr, foundId);
    // AHT20 gives humidity when the Bosch chip is a BMP280 (combo board)
    if (ahtThere && !useBme) useAht = aht.begin(&Wire);
    if (!foundId && !ahtThere) warn = "No sensor found on I2C";
    else if (!foundId) warn = "No pressure sensor found (AHT20 only)";
  }
  if (useBme || useBmp) boschAddr = foundAddr;
  ahtExpected = useAht;

  Serial.printf("[sensor] type=%s -> %s%s%s\n", t.c_str(), Sensors::describe().c_str(),
                warn.length() ? " | " : "", warn.c_str());
}
}  // namespace

namespace Sensors {

bool begin(int sda, int scl, const String& type) {
  wantedType = type.length() ? type : String("auto");
  Wire.begin(sda, scl, 100000);
  detectAndStart();
  return useBme || useBmp;
}

bool read(float& p, float& t, float& h) {
  p = t = h = NAN;

  if (!(useBme || useBmp) && millis() - lastRetryMs > 60000) {
    lastRetryMs = millis();
    detectAndStart();
  }

  float boschT = NAN;
  if (useBme) {
    float pa = bme.readPressure();
    boschT = bme.readTemperature();
    float rh = bme.readHumidity();
    if (!isnan(pa) && pa > 30000 && pa < 120000) {
      p = pa / 100.0f;
      failCount = 0;
    } else if (++failCount >= 3) {
      useBme = false;  // re-detect on the next pass
      failCount = 0;
    }
    if (!isnan(rh)) h = rh;
  } else if (useBmp) {
    float pa = bmp.readPressure();
    boschT = bmp.readTemperature();
    if (!isnan(pa) && pa > 30000 && pa < 120000) {
      p = pa / 100.0f;
      failCount = 0;
    } else if (++failCount >= 3) {
      useBmp = false;
      failCount = 0;
    }
  }

  if (useAht) {
    sensors_event_t hum, temp;
    if (aht.getEvent(&hum, &temp)) {
      t = temp.temperature;  // AHT20 reads closer to ambient than the BMP280 die
      h = hum.relative_humidity;
    } else {
      useAht = false;
    }
  } else if (ahtExpected && millis() - lastAhtRetryMs > 60000) {
    lastAhtRetryMs = millis();
    useAht = aht.begin(&Wire);  // one bad read shouldn't drop humidity until reboot
  }
  if (isnan(t)) t = boschT;
  return !isnan(p);
}

String describe() {
  char addr[8];
  snprintf(addr, sizeof(addr), "0x%02X", boschAddr);
  if (useBme) return String("BME280 @") + addr;
  if (useBmp && useAht) return String("AHT20 + BMP280 @") + addr;
  if (useBmp) return String("BMP280 @") + addr;
  if (useAht) return "AHT20 only";
  return "none";
}

String warning() { return warn; }

}  // namespace Sensors
