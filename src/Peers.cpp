#include "Peers.h"

#include <AsyncUDP.h>
#include <WiFi.h>

#include <vector>

#include "AlertEngine.h"
#include "Config.h"
#include "Net.h"
#include "Shared.h"

namespace {
constexpr uint32_t BEAT_MS = 30000;
constexpr uint32_t ONLINE_MS = 90000;          // 3 missed beats
constexpr uint32_t FORGET_MS = 10UL * 60 * 1000;
constexpr size_t MAX_PEERS = 16;

struct Peer {
  String id, name, host, ip, fw;
  float p = NAN, sl = NAN, t = NAN, h = NAN, rate = NAN;
  String alert;
  uint32_t lastMs = 0;
};

AsyncUDP udp;
bool listening = false;
std::vector<Peer> peers;
SemaphoreHandle_t mtx = nullptr;
uint32_t lastBeatMs = 0;
bool wasConnected = false;
volatile bool replyNow = false;  // a peer said hello: answer on the next loop pass

void putNum(JsonDocument& d, const char* k, float v, int dec) {
  if (!isnan(v)) d[k] = serialized(String(v, dec));
}

void sendBeat(bool hello) {
  JsonDocument d;
  d["bb"] = 1;  // protocol marker
  d["id"] = deviceId;
  {
    Lock l(cfgMutex);
    d["name"] = cfg.deviceName;
  }
  d["host"] = Net::hostname() + ".local";
  d["fw"] = FW_VERSION;
  if (hello) d["hello"] = true;
  putNum(d, "p", live.pressure, 1);
  putNum(d, "sl", live.seaLevel, 1);
  putNum(d, "t", live.tempC, 1);
  putNum(d, "h", live.humidity, 0);
  if (live.rateValid) putNum(d, "rate", live.rate, 2);
  d["alert"] = AlertEngine::activeNames();
  String s;
  serializeJson(d, s);
  udp.broadcastTo(reinterpret_cast<uint8_t*>(const_cast<char*>(s.c_str())), s.length(), Peers::PORT);
}

void onPacket(AsyncUDPPacket& pkt) {
  if (pkt.length() > 600) return;
  JsonDocument d;
  if (deserializeJson(d, pkt.data(), pkt.length()) || (d["bb"] | 0) != 1) return;
  String id = d["id"] | "";
  if (id.isEmpty() || id.length() > 12 || id == deviceId) return;
  Lock l(mtx);
  Peer* p = nullptr;
  for (Peer& x : peers)
    if (x.id == id) p = &x;
  if (!p) {
    if (peers.size() >= MAX_PEERS) {  // full: replace the stalest
      size_t oldest = 0;
      for (size_t i = 1; i < peers.size(); i++)
        if (peers[i].lastMs < peers[oldest].lastMs) oldest = i;
      peers.erase(peers.begin() + oldest);
    }
    peers.push_back(Peer());
    p = &peers.back();
    p->id = id;
  }
  p->name = (const char*)(d["name"] | "");
  p->host = (const char*)(d["host"] | "");
  p->fw = (const char*)(d["fw"] | "");
  p->ip = pkt.remoteIP().toString();
  p->p = d["p"] | NAN;
  p->sl = d["sl"] | NAN;
  p->t = d["t"] | NAN;
  p->h = d["h"] | NAN;
  p->rate = d["rate"] | NAN;
  p->alert = (const char*)(d["alert"] | "");
  p->lastMs = millis();
  if (d["hello"] | false) replyNow = true;
}
}  // namespace

namespace Peers {

void begin() { mtx = xSemaphoreCreateMutex(); }

void loop() {
  bool up = Net::staConnected();
  if (!up) {
    wasConnected = false;
    return;
  }
  if (!listening) {
    listening = udp.listen(PORT);
    if (listening) udp.onPacket(onPacket);
    else return;
  }
  uint32_t now = millis();
  if (!wasConnected) {  // just connected: say hello so peers answer straight away
    wasConnected = true;
    lastBeatMs = now;
    sendBeat(true);
    return;
  }
  if (replyNow || now - lastBeatMs >= BEAT_MS) {
    replyNow = false;
    lastBeatMs = now;
    sendBeat(false);
  }
  static uint32_t lastSweep = 0;
  if (now - lastSweep > 10000) {
    lastSweep = now;
    Lock l(mtx);
    for (size_t i = 0; i < peers.size();)
      if (now - peers[i].lastMs > FORGET_MS) peers.erase(peers.begin() + i);
      else i++;
  }
}

void json(JsonArray out) {
  {
    JsonObject o = out.add<JsonObject>();
    o["self"] = true;
    o["id"] = deviceId;
    {
      Lock l(cfgMutex);
      o["name"] = cfg.deviceName;
    }
    o["host"] = Net::hostname() + ".local";
    o["ip"] = Net::ip();
    o["fw"] = FW_VERSION;
    o["online"] = true;
  }
  uint32_t now = millis();
  Lock l(mtx);
  for (const Peer& p : peers) {
    JsonObject o = out.add<JsonObject>();
    o["self"] = false;
    o["id"] = p.id;
    o["name"] = p.name;
    o["host"] = p.host;
    o["ip"] = p.ip;
    o["fw"] = p.fw;
    o["online"] = now - p.lastMs < ONLINE_MS;
    o["age"] = (now - p.lastMs) / 1000;
    if (!isnan(p.p)) o["p"] = p.p;
    if (!isnan(p.sl)) o["sl"] = p.sl;
    if (!isnan(p.t)) o["t"] = p.t;
    if (!isnan(p.h)) o["h"] = p.h;
    if (!isnan(p.rate)) o["rate"] = p.rate;
    o["alert"] = p.alert;
  }
}

size_t onlineCount() {
  uint32_t now = millis();
  size_t n = 0;
  Lock l(mtx);
  for (const Peer& p : peers)
    if (now - p.lastMs < ONLINE_MS) n++;
  return n;
}

}  // namespace Peers
