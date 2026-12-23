#include "Config.h"

#include <LittleFS.h>

#include "Led.h"
#include "Shared.h"

AppConfig cfg;
String deviceId;

static const char* CFG_PATH = "/config.json";
static const char* CFG_TMP = "/config.tmp";

namespace {

template <typename T>
bool getNum(JsonVariantConst o, const char* k, T& dst) {
  JsonVariantConst v = o[k];
  if (v.is<float>() || v.is<long>()) {
    T nv = v.as<T>();
    bool changed = (nv != dst);
    dst = nv;
    return changed;
  }
  return false;
}

bool getBool(JsonVariantConst o, const char* k, bool& dst) {
  JsonVariantConst v = o[k];
  if (v.is<bool>()) {
    bool nv = v.as<bool>();
    bool changed = nv != dst;
    dst = nv;
    return changed;
  }
  return false;
}

bool getStr(JsonVariantConst o, const char* k, String& dst) {
  JsonVariantConst v = o[k];
  if (v.is<const char*>()) {
    String nv = v.as<const char*>();
    nv.trim();
    bool changed = nv != dst;
    dst = nv;
    return changed;
  }
  return false;
}

// Empty = keep, "-" = clear. When loading from flash, assign as-is.
bool getSecret(JsonVariantConst o, const char* k, String& dst, bool loading) {
  JsonVariantConst v = o[k];
  if (!v.is<const char*>()) return false;
  String nv = v.as<const char*>();
  if (loading) {
    dst = nv;
    return false;
  }
  if (nv.isEmpty()) return false;
  if (nv == "-") nv = "";
  bool changed = nv != dst;
  dst = nv;
  return changed;
}

template <typename T>
T clampv(T v, T lo, T hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

void sanitize() {
  cfg.windowMin = clampv<uint16_t>(cfg.windowMin, 10, 360);
  cfg.retentionDays = clampv<uint16_t>(cfg.retentionDays, 1, 365);
  cfg.flushMin = clampv<uint8_t>(cfg.flushMin, 1, 60);
  cfg.summaryHour = clampv<uint8_t>(cfg.summaryHour, 0, 23);
  for (AlertRule& r : cfg.rules) {
    if (!r.isLevel) r.threshold = clampv(fabsf(r.threshold), 0.05f, 50.0f);
    else if (r.metric == 1) r.threshold = clampv(r.threshold, -40.0f, 85.0f);   // °C
    else if (r.metric == 2) r.threshold = clampv(r.threshold, 0.0f, 100.0f);    // %
    else if (r.metric == 3) r.threshold = clampv(r.threshold, 300.0f, 1100.0f); // mbar, local
    else r.threshold = clampv(r.threshold, 800.0f, 1100.0f);                   // mbar
    if (!r.isLevel) r.metric = 0;
    r.holdMin = clampv<uint16_t>(r.holdMin, 0, 720);
    r.windowMin = clampv<uint16_t>(r.windowMin, 10, 360);
    r.cooldownMin = clampv<uint16_t>(r.cooldownMin, 0, 1440);
    r.repeatMin = clampv<uint16_t>(r.repeatMin, 0, 1440);
    r.clearPct = clampv<uint8_t>(r.clearPct, 10, 100);
    r.hysteresis = clampv(r.hysteresis, 0.1f, 20.0f);
    r.priority = clampv<uint8_t>(r.priority, 1, 5);
    if (r.isLevel && r.dir == 0) r.dir = -1;
    if (r.name.isEmpty()) r.name = "Rule " + String(r.id);
  }
  cfg.ledMode = clampv<uint8_t>(cfg.ledMode, 0, 2);
  cfg.ledBright = clampv<uint8_t>(cfg.ledBright, 1, 100);
  cfg.ledNear = clampv<uint8_t>(cfg.ledNear, 0, 99);
  cfg.ledQuietStart = clampv<uint8_t>(cfg.ledQuietStart, 0, 23);
  cfg.ledQuietEnd = clampv<uint8_t>(cfg.ledQuietEnd, 0, 23);
  if (!Led::pinAllowed(cfg.ledPin)) cfg.ledPin = LED_PIN_DEFAULT;
  cfg.altitudeM = clampv(cfg.altitudeM, -500.0f, 9000.0f);
  cfg.tempOffset = clampv(cfg.tempOffset, -20.0f, 20.0f);
  cfg.humOffset = clampv(cfg.humOffset, -50.0f, 50.0f);
  cfg.pressOffset = clampv(cfg.pressOffset, -50.0f, 50.0f);
  if (cfg.mqttPort == 0) cfg.mqttPort = 1883;
  if (cfg.mqttPrefix.isEmpty()) cfg.mqttPrefix = "homeassistant";
  if (cfg.ntfyServer.isEmpty()) cfg.ntfyServer = "https://ntfy.sh";
  while (cfg.ntfyServer.endsWith("/")) cfg.ntfyServer.remove(cfg.ntfyServer.length() - 1);
  while (cfg.mqttBase.endsWith("/")) cfg.mqttBase.remove(cfg.mqttBase.length() - 1);
  // empty, or the default from before the rename: use the new product name
  if (cfg.deviceName.isEmpty() || cfg.deviceName == "Pressure Monitor") cfg.deviceName = PRODUCT_NAME;
  if (cfg.mqttBase == String(OLD_MQTT_PREFIX "/") + deviceId) cfg.mqttBase = "";  // old default: use the new one
  if (cfg.apPass.length() < 8 || cfg.apPass.length() > 63) cfg.apPass = DEFAULT_AP_PASS;  // WPA2 limits
  if (cfg.tz.isEmpty()) cfg.tz = "EST5EDT,M3.2.0,M11.1.0";
  if (cfg.ntpServer.isEmpty()) cfg.ntpServer = "pool.ntp.org";
  if (cfg.sensorType != "bme280" && cfg.sensorType != "aht20_bmp280" && cfg.sensorType != "bmp280")
    cfg.sensorType = "auto";
}

struct DestName {
  uint8_t bit;
  const char* name;
};
const DestName DESTS[] = {{DEST_NTFY, "ntfy"}, {DEST_HA, "ha"}, {DEST_DISCORD, "discord"},
                          {DEST_WEBHOOK, "webhook"}};

AlertRule ruleFromJson(JsonObjectConst o) {
  AlertRule r;
  r.id = o["id"] | 0;
  r.enabled = o["en"] | true;
  r.name = (const char*)(o["name"] | "");
  r.name.trim();
  if (r.name.length() > 31) r.name = r.name.substring(0, 31);
  String type = o["type"] | "rate";  // rate | level (sea-level pressure) | local (pressure) | temp | hum
  r.isLevel = type == "level" || type == "local" || type == "temp" || type == "hum";
  r.metric = type == "temp" ? 1 : (type == "hum" ? 2 : (type == "local" ? 3 : 0));
  r.holdMin = o["hold"] | 0;
  String dir = o["dir"] | (r.isLevel ? "below" : "fall");
  if (r.isLevel) r.dir = dir == "above" ? 1 : -1;
  else r.dir = dir == "rise" ? 1 : (dir == "either" ? 0 : -1);
  r.threshold = o["thr"] | r.threshold;
  r.windowMin = o["win"] | r.windowMin;
  r.cooldownMin = o["cool"] | r.cooldownMin;
  r.repeatMin = o["rep"] | r.repeatMin;
  r.clearPct = o["clr"] | r.clearPct;
  r.hysteresis = o["hyst"] | r.hysteresis;
  r.notifyClear = o["nclr"] | true;
  r.priority = o["pri"] | r.priority;
  r.led = o["led"] | true;
  if (o["to"].is<JsonArrayConst>()) {
    r.dests = 0;
    for (JsonVariantConst v : o["to"].as<JsonArrayConst>()) {
      String n = v | "";
      for (const DestName& d : DESTS)
        if (n == d.name) r.dests |= d.bit;
    }
  }
  return r;
}

void setRules(std::vector<AlertRule> rules) {
  if (rules.size() > MAX_RULES) rules.resize(MAX_RULES);
  // keep valid unique ids, give the rest the next free id
  bool used[256] = {false};
  for (AlertRule& r : rules) {
    if (r.id == 0 || used[r.id]) r.id = 0;
    else used[r.id] = true;
  }
  for (AlertRule& r : rules) {
    if (r.id) continue;
    for (int i = 1; i < 256; i++)
      if (!used[i]) {
        r.id = i;
        used[i] = true;
        break;
      }
  }
  cfg.rules = rules;
}
}  // namespace

namespace ConfigStore {

std::vector<AlertRule> defaultRules() {
  AlertRule rise;
  rise.id = 1;
  rise.name = "Rising fast";
  rise.dir = 1;
  rise.threshold = 1.5f;
  rise.priority = 5;  // the default rules are the "wake me up" ones: max / urgent
  AlertRule fall;
  fall.id = 2;
  fall.name = "Falling fast";
  fall.dir = -1;
  fall.threshold = 1.5f;
  fall.priority = 5;
  return {rise, fall};
}

const char* typeName(const AlertRule& r) {
  if (!r.isLevel) return "rate";
  return r.metric == 1 ? "temp" : (r.metric == 2 ? "hum" : (r.metric == 3 ? "local" : "level"));
}

const char* dirName(const AlertRule& r) {
  if (r.isLevel) return r.dir > 0 ? "above" : "below";
  return r.dir > 0 ? "rise" : (r.dir < 0 ? "fall" : "either");
}

void ruleToJson(const AlertRule& r, JsonObject o) {
  o["id"] = r.id;
  o["en"] = r.enabled;
  o["name"] = r.name;
  o["type"] = typeName(r);
  o["dir"] = dirName(r);
  o["thr"] = r.threshold;
  o["win"] = r.windowMin;
  o["hold"] = r.holdMin;
  o["cool"] = r.cooldownMin;
  o["rep"] = r.repeatMin;
  o["clr"] = r.clearPct;
  o["hyst"] = r.hysteresis;
  o["nclr"] = r.notifyClear;
  o["pri"] = r.priority;
  o["led"] = r.led;
  JsonArray to = o["to"].to<JsonArray>();
  for (const DestName& d : DESTS)
    if (r.dests & d.bit) to.add(d.name);
}

void begin() {
  uint64_t mac = ESP.getEfuseMac();
  char id[7];
  snprintf(id, sizeof(id), "%02x%02x%02x", (uint8_t)(mac >> 24), (uint8_t)(mac >> 32),
           (uint8_t)(mac >> 40));
  deviceId = id;
  {
    Lock l(cfgMutex);
    cfg.rules = defaultRules();
  }
  if (!load()) {
    Serial.println("[cfg] no saved config, using defaults");
  }
}

bool load() {
  JsonDocument doc;
  {
    Lock l(fsMutex);
    File f = LittleFS.open(CFG_PATH, "r");
    if (!f) {
      // power lost between removing config.json and renaming config.tmp in save()
      f = LittleFS.open(CFG_TMP, "r");
      if (!f) return false;
      Serial.println("[cfg] config.json missing, using config.tmp");
    }
    DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (err) {
      Serial.printf("[cfg] parse error: %s\n", err.c_str());
      return false;
    }
  }
  bool w, n;
  fromJson(doc.as<JsonVariantConst>(), true, w, n);
  Serial.println("[cfg] loaded");
  return true;
}

bool save() {
  JsonDocument doc;
  toJson(doc, true);
  Lock l(fsMutex);
  File f = LittleFS.open(CFG_TMP, "w");
  if (!f) return false;
  size_t n = serializeJson(doc, f);
  f.close();
  if (n == 0) return false;
  LittleFS.remove(CFG_PATH);
  bool ok = LittleFS.rename(CFG_TMP, CFG_PATH);
  Serial.printf("[cfg] saved (%s)\n", ok ? "ok" : "rename failed");
  return ok;
}

void factoryReset() {
  {
    Lock l(fsMutex);
    LittleFS.remove(CFG_PATH);
    LittleFS.remove(CFG_TMP);  // else load() would fall back to it
  }
  Lock l(cfgMutex);
  cfg = AppConfig();
  cfg.rules = defaultRules();
}

void toJson(JsonDocument& doc, bool includeSecrets) {
  Lock l(cfgMutex);
  doc["name"] = cfg.deviceName;
  doc["tz"] = cfg.tz;
  doc["ntp"] = cfg.ntpServer;
  doc["alt"] = cfg.altitudeM;
  doc["altAuto"] = cfg.altAuto;
  doc["geo"] = cfg.geo;
  doc["updChk"] = cfg.updCheck;
  doc["tOff"] = cfg.tempOffset;
  doc["hOff"] = cfg.humOffset;
  doc["pOff"] = cfg.pressOffset;
  doc["sensor"] = cfg.sensorType;
  doc["ssid"] = cfg.wifiSsid;
  doc["setupDone"] = cfg.setupDone;
  doc["ipStatic"] = cfg.ipStatic;
  doc["sIp"] = cfg.ipAddr;
  doc["sGw"] = cfg.ipGw;
  doc["sMask"] = cfg.ipMask;
  doc["sDns1"] = cfg.ipDns1;
  doc["sDns2"] = cfg.ipDns2;
  doc["window"] = cfg.windowMin;
  JsonArray rules = doc["rules"].to<JsonArray>();
  for (const AlertRule& r : cfg.rules) ruleToJson(r, rules.add<JsonObject>());
  doc["retention"] = cfg.retentionDays;
  doc["flushMin"] = cfg.flushMin;
  doc["tempF"] = cfg.tempF;
  doc["sumOn"] = cfg.summaryOn;
  doc["sumHour"] = cfg.summaryHour;
  doc["ledMode"] = cfg.ledMode;
  doc["ledBri"] = cfg.ledBright;
  doc["ledBeat"] = cfg.ledBeat;
  doc["ledNear"] = cfg.ledNear;
  doc["ledQs"] = cfg.ledQuietStart;
  doc["ledQe"] = cfg.ledQuietEnd;
  doc["ledQa"] = cfg.ledQuietAlerts;
  doc["ledPin"] = cfg.ledPin;
  doc["ledRgb"] = cfg.ledRgb;
  doc["ntfyEn"] = cfg.ntfyEnabled;
  doc["ntfyServer"] = cfg.ntfyServer;
  doc["ntfyTopic"] = cfg.ntfyTopic;
  doc["ntfySys"] = cfg.ntfySystem;
  doc["ntfySysTopic"] = cfg.ntfySysTopic;
  doc["hideNet"] = cfg.hideNet;
  doc["mqttEn"] = cfg.mqttEnabled;
  doc["mqttHost"] = cfg.mqttHost;
  doc["mqttPort"] = cfg.mqttPort;
  doc["mqttUser"] = cfg.mqttUser;
  doc["mqttPrefix"] = cfg.mqttPrefix;
  doc["mqttBase"] = cfg.mqttBase;
  doc["haCtl"] = cfg.haCtl;
  doc["discEn"] = cfg.discordEnabled;
  doc["hookEn"] = cfg.webhookEnabled;
  doc["hookUrl"] = cfg.webhookUrl;

  if (includeSecrets) {
    doc["adminPass"] = cfg.adminPass;
    doc["wpass"] = cfg.wifiPass;
    doc["apPass"] = cfg.apPass;
    doc["ntfyToken"] = cfg.ntfyToken;
    doc["mqttPass"] = cfg.mqttPass;
    doc["discUrl"] = cfg.discordUrl;
  } else {
    doc["adminPass"] = "";
    doc["wpass"] = "";
    doc["apPass"] = "";
    doc["ntfyToken"] = "";
    doc["mqttPass"] = "";
    doc["discUrl"] = "";
    JsonObject has = doc["_has"].to<JsonObject>();
    has["adminPass"] = !cfg.adminPass.isEmpty();
    has["wpass"] = !cfg.wifiPass.isEmpty();
    has["apPass"] = true;
    has["ntfyToken"] = !cfg.ntfyToken.isEmpty();
    has["mqttPass"] = !cfg.mqttPass.isEmpty();
    has["discUrl"] = !cfg.discordUrl.isEmpty();
    doc["_id"] = deviceId;
    doc["_defaultBase"] = String(MQTT_PREFIX "/") + deviceId;
  }
}

void fromJson(JsonVariantConst o, bool loading, bool& wifiChanged, bool& netChanged) {
  wifiChanged = false;
  netChanged = false;
  Lock l(cfgMutex);
  getStr(o, "name", cfg.deviceName);
  getSecret(o, "adminPass", cfg.adminPass, loading);
  netChanged |= getStr(o, "tz", cfg.tz);
  netChanged |= getStr(o, "ntp", cfg.ntpServer);
  getNum(o, "alt", cfg.altitudeM);
  if (!getBool(o, "altAuto", cfg.altAuto) && loading && cfg.altitudeM != 0)
    cfg.altAuto = false;  // config from before this setting: keep an altitude that was typed in
  getBool(o, "geo", cfg.geo);
  getBool(o, "updChk", cfg.updCheck);
  getNum(o, "tOff", cfg.tempOffset);
  getNum(o, "hOff", cfg.humOffset);
  getNum(o, "pOff", cfg.pressOffset);
  // sensor type is applied at boot, so a change reboots (reported via wifiChanged)
  wifiChanged |= getStr(o, "sensor", cfg.sensorType);

  wifiChanged |= getStr(o, "ssid", cfg.wifiSsid);
  if (loading && !getBool(o, "setupDone", cfg.setupDone))
    cfg.setupDone = cfg.wifiSsid.length() > 0;  // config from before this flag: an existing unit is set up
  wifiChanged |= getSecret(o, "wpass", cfg.wifiPass, loading);
  // static IP: applied when Wi-Fi starts, so a change reboots
  wifiChanged |= getBool(o, "ipStatic", cfg.ipStatic);
  wifiChanged |= getStr(o, "sIp", cfg.ipAddr);
  wifiChanged |= getStr(o, "sGw", cfg.ipGw);
  wifiChanged |= getStr(o, "sMask", cfg.ipMask);
  wifiChanged |= getStr(o, "sDns1", cfg.ipDns1);
  wifiChanged |= getStr(o, "sDns2", cfg.ipDns2);
  {
    // setup network password: "-" resets to the default; too short / long is ignored (WPA2: 8-63)
    String ap = cfg.apPass;
    if (getSecret(o, "apPass", ap, loading) || loading) {
      if (ap.isEmpty()) ap = DEFAULT_AP_PASS;
      if (ap.length() >= 8 && ap.length() <= 63 && ap != cfg.apPass) {
        cfg.apPass = ap;
        if (!loading) wifiChanged = true;  // applies when the AP restarts
      }
    }
  }

  getNum(o, "window", cfg.windowMin);
  if (o["rules"].is<JsonArrayConst>()) {
    std::vector<AlertRule> rules;
    for (JsonObjectConst ro : o["rules"].as<JsonArrayConst>()) rules.push_back(ruleFromJson(ro));
    setRules(rules);
  }
  getNum(o, "retention", cfg.retentionDays);
  getNum(o, "flushMin", cfg.flushMin);
  getBool(o, "tempF", cfg.tempF);
  getBool(o, "sumOn", cfg.summaryOn);
  getNum(o, "sumHour", cfg.summaryHour);

  getNum(o, "ledMode", cfg.ledMode);
  getNum(o, "ledBri", cfg.ledBright);
  getBool(o, "ledBeat", cfg.ledBeat);
  getNum(o, "ledNear", cfg.ledNear);
  getNum(o, "ledQs", cfg.ledQuietStart);
  getNum(o, "ledQe", cfg.ledQuietEnd);
  getBool(o, "ledQa", cfg.ledQuietAlerts);
  // the LED driver is set up at boot, so a pin or type change reboots
  {
    int8_t pin = cfg.ledPin;
    getNum(o, "ledPin", pin);
    if (pin != cfg.ledPin && Led::pinAllowed(pin)) {
      cfg.ledPin = pin;
      wifiChanged = true;
    }
  }
  wifiChanged |= getBool(o, "ledRgb", cfg.ledRgb);

  getBool(o, "ntfyEn", cfg.ntfyEnabled);
  getStr(o, "ntfyServer", cfg.ntfyServer);
  getStr(o, "ntfyTopic", cfg.ntfyTopic);
  getBool(o, "ntfySys", cfg.ntfySystem);
  getStr(o, "ntfySysTopic", cfg.ntfySysTopic);
  getBool(o, "hideNet", cfg.hideNet);
  getSecret(o, "ntfyToken", cfg.ntfyToken, loading);

  netChanged |= getBool(o, "mqttEn", cfg.mqttEnabled);
  netChanged |= getStr(o, "mqttHost", cfg.mqttHost);
  netChanged |= getNum(o, "mqttPort", cfg.mqttPort);
  netChanged |= getStr(o, "mqttUser", cfg.mqttUser);
  netChanged |= getSecret(o, "mqttPass", cfg.mqttPass, loading);
  netChanged |= getStr(o, "mqttPrefix", cfg.mqttPrefix);
  netChanged |= getStr(o, "mqttBase", cfg.mqttBase);
  netChanged |= getBool(o, "haCtl", cfg.haCtl);
  netChanged |= getStr(o, "name", cfg.deviceName);  // HA device name

  getBool(o, "discEn", cfg.discordEnabled);
  getSecret(o, "discUrl", cfg.discordUrl, loading);
  getBool(o, "hookEn", cfg.webhookEnabled);
  getStr(o, "hookUrl", cfg.webhookUrl);

  sanitize();
}

}  // namespace ConfigStore
