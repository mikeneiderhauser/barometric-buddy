#include "FwUpdate.h"

#include <HTTPClient.h>
#include <Preferences.h>
#include <Update.h>
#include <WiFiClientSecure.h>

#include <memory>

#include "Config.h"
#include "Net.h"
#include "Notify.h"
#include "Shared.h"
#include "Version.h"

#ifdef UPDATE_PINNED_CA
#include "update_ca.h"  // a few pinned roots, for a board without room for the full bundle (opt-in)
#else
// The IDF's CA bundle (Mozilla roots), linked into the Arduino core's mbedtls
extern const uint8_t x509_crt_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t x509_crt_bundle_end[] asm("_binary_x509_crt_bundle_end");
#endif

namespace {
constexpr const char* API_URL = "https://api.github.com/repos/" UPDATE_REPO "/releases/latest";
constexpr const char* ASSET = "barobuddy-" FW_ENV ".bin";
constexpr uint32_t FIRST_AFTER_MS = 90UL * 1000;         // after Wi-Fi: let "Started" and Geo go first
constexpr uint32_t EVERY_MS = 24UL * 60 * 60 * 1000;     // daily
constexpr uint32_t RETRY_MS = 60UL * 60 * 1000;          // after a failed check
constexpr int MAX_BODY = 64 * 1024;                      // release JSON, notes included
constexpr int TOO_MANY_REDIRECTS = -1000;               // Get::run, not an HTTPClient code

SemaphoreHandle_t mtx = nullptr;
String status = "not checked yet";
String latest;        // tag of the latest release, "" = unknown
String releaseUrl;    // its GitHub page
String binUrl;        // our board's .bin in it, "" = not in that release
uint32_t binSize = 0;
uint32_t checkedEpoch = 0;
bool newer = false;
int progress = -1;    // install progress in %, -1 = not installing

volatile bool checkReq = false, installReq = false;
volatile bool running = false, inst = false;
volatile bool notifyPending = false;
uint32_t wifiUpMs = 0, lastTryMs = 0;
bool lastOk = false;

void setStatus(const String& s) {
  Lock l(mtx);
  status = s;
}

// HTTPS with the server checked against trusted roots (unlike ntfy / Geo, this downloads firmware)
void secure(WiFiClientSecure& c) {
#ifdef UPDATE_PINNED_CA
  c.setCACert(UPDATE_CA_PEM);
#else
  c.setCACertBundle(x509_crt_bundle_start, x509_crt_bundle_end - x509_crt_bundle_start);
#endif
  c.setTimeout(15);  // seconds
}

// One HTTPS GET that follows redirects itself, with a new TLS client per hop: the Arduino core's
// NetworkClientSecure loses the CA bundle after its first connection, so HTTPClient's own redirect
// handling (which reconnects the same client) fails the handshake ("No CA Chain is set"). GitHub
// redirects release downloads to its asset host, and a renamed repo's API URLs too.
struct Get {
  std::unique_ptr<WiFiClientSecure> client;  // declared first: destroyed after http
  std::unique_ptr<HTTPClient> http;
  ~Get() { close(); }
  void close() {
    if (http) http->end();
    http.reset();
    client.reset();
  }
  int run(String url, const char* accept) {
    for (int hop = 0; hop < 5; hop++) {
      close();
      client.reset(new WiFiClientSecure());
      secure(*client);
      http.reset(new HTTPClient());
      http->useHTTP10(true);  // no chunked encoding: the body length is known
      http->setTimeout(15000);
      http->setUserAgent("BarometricBuddy/" FW_VERSION);
      http->setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
      const char* keep[] = {"Location"};
      http->collectHeaders(keep, 1);
      if (!http->begin(*client, url)) return HTTPC_ERROR_CONNECTION_REFUSED;
      if (accept) http->addHeader("Accept", accept);
      int code = http->GET();
      if (code != 301 && code != 302 && code != 303 && code != 307 && code != 308) return code;
      String loc = http->header("Location");
      if (!loc.startsWith("https://")) return code;  // GitHub sends absolute https URLs
      url = loc;
    }
    return TOO_MANY_REDIRECTS;  // too many redirects
  }
};

String codeText(int code) {
  if (code == TOO_MANY_REDIRECTS) return "too many redirects";
  return code < 0 ? String(HTTPClient::errorToString(code)) : "HTTP " + String(code);
}

bool chipMatches(const uint8_t* data, size_t len) {
#ifdef CONFIG_IDF_FIRMWARE_CHIP_ID
  if (len < 14 || data[0] != 0xE9) return false;
  return (uint16_t)(data[12] | (data[13] << 8)) == CONFIG_IDF_FIRMWARE_CHIP_ID;
#else
  return len > 0 && data[0] == 0xE9;
#endif
}

void checkTask(void*) {
  int code;
  bool ok = false;
  String msg, tag, url, page;
  uint32_t size = 0;
  {
    Get g;
    code = g.run(API_URL, "application/vnd.github+json");
    HTTPClient& http = *g.http;
    if (code == 200) {
      JsonDocument filter;
      filter["tag_name"] = true;
      filter["html_url"] = true;
      filter["assets"][0]["name"] = true;
      filter["assets"][0]["browser_download_url"] = true;
      filter["assets"][0]["size"] = true;
      // Read the whole body first (the client honours Content-Length); parsing straight from the TLS
      // stream ended early (IncompleteInput). A release's JSON is ~10 KB plus its notes.
      int len = http.getSize();
      String body = len > 0 && len <= MAX_BODY ? http.getString() : String();
      JsonDocument d;
      DeserializationError e = body.length() ? deserializeJson(d, body, DeserializationOption::Filter(filter))
                                             : DeserializationError(DeserializationError::IncompleteInput);
      if (len > MAX_BODY) Serial.printf("[update] release info too large (%d bytes)\n", len);
      tag = d["tag_name"] | "";
      page = d["html_url"] | "";
      for (JsonObject a : d["assets"].as<JsonArray>()) {
        if (strcmp(a["name"] | "", ASSET) == 0) {
          url = a["browser_download_url"] | "";
          size = a["size"] | 0;
        }
      }
      if (e || tag.isEmpty()) {
        code = -2;
        msg = String("could not read the release info (") + (e ? e.c_str() : "no tag_name") + ")";
        Serial.println("[update] " + msg);
      }
    }
    http.end();
  }

  if (code == 200) {
    bool isNew = Version::isNewer(tag.c_str(), FW_VERSION);
    ok = true;
    if (!Version::parse(FW_VERSION).ok) msg = "this build (" FW_VERSION ") has no version tag, can't compare";
    else if (!isNew) msg = "up to date";
    else if (url.isEmpty()) msg = "release " + tag + " has no " + ASSET;
    else msg = "update available";
    Lock l(mtx);
    latest = tag;
    releaseUrl = page;
    binUrl = url;
    binSize = size;
    newer = isNew && url.length();
    checkedEpoch = timeValid() ? nowEpoch() : 0;
    if (newer) notifyPending = true;
  } else if (code == 404) {
    ok = true;  // the repo has no release yet
    msg = "no release published yet";
    Lock l(mtx);
    latest = "";
    newer = false;
    checkedEpoch = timeValid() ? nowEpoch() : 0;
  } else if (code == 403 || code == 429) {
    msg = "GitHub rate limit, will retry";
  } else if (msg.isEmpty()) {
    msg = code < 0 ? "could not reach GitHub (" + codeText(code) + ")" : "GitHub answered HTTP " + String(code);
  }
  Serial.printf("[upd] check: %s (running " FW_VERSION ")\n", msg.c_str());
  setStatus(msg);
  lastOk = ok;
  running = false;
  vTaskDelete(nullptr);
}

void installTask(void*) {
  String url;
  {
    Lock l(mtx);
    url = binUrl;
    progress = 0;
  }
  String err;
  Serial.printf("[upd] installing %s\n", url.c_str());
  {
    Get g;
    int code = g.run(url, nullptr);  // github.com redirects to the asset host
    HTTPClient& http = *g.http;
    int total = http.getSize();
    if (code != 200) {
      err = codeText(code);
    } else if (total <= 0) {
      err = "unknown size";
    } else if (!Update.begin(total, U_FLASH)) {
      err = String("can't start: ") + Update.errorString();
    } else {
      NetworkClient* s = http.getStreamPtr();
      static uint8_t buf[4096];
      int got = 0;
      uint32_t lastData = millis();
      while (got < total && err.isEmpty()) {
        size_t avail = s->available();
        if (!avail) {
          if (!http.connected() || millis() - lastData > 20000) err = "download stopped";
          else delay(5);
          continue;
        }
        int n = s->readBytes(buf, avail < sizeof(buf) ? avail : sizeof(buf));
        if (n <= 0) continue;
        if (got == 0 && !chipMatches(buf, n)) err = "the release file isn't firmware for this board";
        else if (Update.write(buf, n) != (size_t)n) err = String("write failed: ") + Update.errorString();
        got += n;
        lastData = millis();
        g_otaLastMs = lastData;  // status LED shows the update
        Lock l(mtx);
        progress = (int)((int64_t)got * 100 / total);
      }
      if (err.isEmpty() && !Update.end(true)) err = String("image check failed: ") + Update.errorString();
      if (err.length() && Update.isRunning()) Update.abort();
    }
    http.end();
  }
  if (err.isEmpty()) {
    Serial.println("[upd] installed, restarting");
    setStatus("installed, restarting");
    g_requestReboot = true;
  } else {
    Serial.printf("[upd] install failed: %s\n", err.c_str());
    setStatus("install failed: " + err);
    Lock l(mtx);
    progress = -1;
  }
  inst = false;
  running = false;
  vTaskDelete(nullptr);
}

void startTask(TaskFunction_t fn, const char* name) {
  running = true;
  if (xTaskCreatePinnedToCore(fn, name, 10240, nullptr, 1, nullptr, 0) != pdPASS) {
    running = false;
    inst = false;
    setStatus("could not start");
  }
}

// One message per release: remember which version was announced.
void notifyIfNew() {
  String tag, url;
  {
    Lock l(mtx);
    tag = latest;
    url = releaseUrl;
  }
  Preferences p;
  if (!p.begin("pm", false)) return;
  String seen = p.getString("updSeen", "");
  if (seen != tag) {
    p.putString("updSeen", tag);
    Notify::system("Update available",
                   "Firmware " + tag + " is available (this unit runs " FW_VERSION
                   "). Install it from the System tab under Firmware update. Release notes: " + url,
                   3, "package");
  }
  p.end();
}
}  // namespace

namespace FwUpdate {

void begin() { mtx = xSemaphoreCreateMutex(); }

void requestCheck() { checkReq = true; }

bool requestInstall(String& err) {
  Lock l(mtx);
  if (running) {
    err = inst ? "already installing" : "a check is running, try again in a few seconds";
    return false;
  }
  if (!newer || binUrl.isEmpty()) {
    err = "no newer firmware to install; check for updates first";
    return false;
  }
  installReq = true;
  return true;
}

bool busy() { return running; }
bool installing() { return inst; }

void loop() {
  if (notifyPending) {
    notifyPending = false;
    notifyIfNew();
  }
  if (running) return;
  if (!Net::ready()) {
    wifiUpMs = 0;
    return;
  }
  uint32_t now = millis();
  if (!wifiUpMs) wifiUpMs = now;

  if (installReq) {
    installReq = false;
    inst = true;
    setStatus("installing");
    startTask(installTask, "updinst");
    return;
  }

  bool due = checkReq;
  if (!due && cfg.updCheck && now - wifiUpMs > FIRST_AFTER_MS) {
    if (!lastTryMs) due = true;
    else due = now - lastTryMs > (lastOk ? EVERY_MS : RETRY_MS);
  }
  if (!due) return;
  checkReq = false;
  lastTryMs = now;
  setStatus("checking");
  startTask(checkTask, "updchk");
}

void statusJson(JsonObject o) {
  Lock l(mtx);
  o["on"] = cfg.updCheck;
  o["status"] = status;
  o["repo"] = UPDATE_REPO;
  if (latest.length()) o["latest"] = latest;
  if (releaseUrl.length()) o["url"] = releaseUrl;
  o["newer"] = newer;
  if (newer && binSize) o["size"] = binSize;
  if (checkedEpoch) o["t"] = checkedEpoch;
  o["busy"] = (bool)running;
  o["installing"] = (bool)inst;
  if (progress >= 0) o["progress"] = progress;
}

}  // namespace FwUpdate
