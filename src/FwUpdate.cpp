#include "FwUpdate.h"

#include <HTTPClient.h>
#include <Preferences.h>
#include <Update.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>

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
// github.com answers this with a redirect to /releases/tag/<tag>: the tag without reading any JSON
// (the API's release JSON is ~15 KB, which a classic ESP32 short of heap couldn't read whole)
constexpr const char* LATEST_URL = "https://github.com/" UPDATE_REPO "/releases/latest";
constexpr const char* DL_BASE = "https://github.com/" UPDATE_REPO "/releases/download/";
constexpr const char* ASSET = "barobuddy-" FW_ENV ".bin";
constexpr uint32_t FIRST_AFTER_MS = 90UL * 1000;         // after Wi-Fi: let "Started" and Geo go first
constexpr uint32_t EVERY_MS = 24UL * 60 * 60 * 1000;     // daily
constexpr uint32_t RETRY_MS = 60UL * 60 * 1000;          // after a failed check
constexpr int TOO_MANY_REDIRECTS = -1000;               // Get::run, not an HTTPClient code
constexpr int TRIES = 3;                                // check / install attempts after a connection failure
constexpr uint32_t TRY_GAP_MS = 20UL * 1000;            // between them

SemaphoreHandle_t mtx = nullptr;
String status = "not checked yet";
String latest;        // tag of the latest release, "" = unknown
String releaseUrl;    // its GitHub page
String binUrl;        // our board's .bin in it, "" = not in that release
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

// HTTPS with the server checked against trusted roots (unlike ntfy / Geo, this downloads firmware).
// verify = false only for the update check on boards without PSRAM: checking GitHub's certificate chain
// needs RSA work on top of the TLS buffers, which often doesn't fit their fragmented heap ("X509 - A fatal
// error ... vrfy callback failed"). The check only reads a version number; the install always verifies.
void secure(WiFiClientSecure& c, bool verify) {
  c.setTimeout(15);  // seconds
  if (!verify) {
    c.setInsecure();
    return;
  }
#ifdef UPDATE_PINNED_CA
  c.setCACert(UPDATE_CA_PEM);
#else
  c.setCACertBundle(x509_crt_bundle_start, x509_crt_bundle_end - x509_crt_bundle_start);
#endif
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
  String location;  // with stopAt: the redirect target that matched it
  String err;       // after a failed connection: why (DNS, TLS error, no TCP connection) and free memory
  bool verify = true;  // check the server's certificate (see secure())
  // stopAt: return the redirect (its code, target in `location`) once its target contains this
  int run(String url, const char* accept, const char* stopAt = nullptr) {
    location = "";
    for (int hop = 0; hop < 5; hop++) {
      close();
      client.reset(new WiFiClientSecure());
      secure(*client, verify);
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
      if (code < 0) explain(url);
      if (code != 301 && code != 302 && code != 303 && code != 307 && code != 308) return code;
      String loc = http->header("Location");
      if (!loc.startsWith("https://")) return code;  // GitHub sends absolute https URLs
      if (stopAt && loc.indexOf(stopAt) >= 0) {
        location = loc;
        return code;
      }
      url = loc;
    }
    return TOO_MANY_REDIRECTS;  // too many redirects
  }
  // HTTPClient reports every failed connection as "connection refused": find out which step failed, so a
  // remote unit (and Home Assistant's Update check sensor) can tell a blocked network from low memory
  void explain(const String& url) {
    char tls[96] = "";
    int e = client ? client->lastError(tls, sizeof(tls)) : 0;
    int s = url.indexOf("://") + 3;
    String host = url.substring(s, url.indexOf('/', s));
    IPAddress ip;
    if (!WiFi.hostByName(host.c_str(), ip)) err = "DNS lookup of " + host + " failed";
    else if (e) err = host + " (" + ip.toString() + "): TLS error " + String(e) + ", " + tls;
    else err = host + " (" + ip.toString() + "): no connection";
    err += "; largest free memory block " + String(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024) + " KB";
  }
};

String codeText(int code) {
  if (code == TOO_MANY_REDIRECTS) return "too many redirects";
  return code < 0 ? String(HTTPClient::errorToString(code)) : "HTTP " + String(code);
}

constexpr int NO_MEMORY = -1000;

// Without PSRAM a TLS connection competes with everything else for the heap; when memory is this short
// the connection would fail anyway (and an allocation failure in mbedTLS can take the unit down), so say so.
bool heapOk(String& why) {
  if (psramFound()) return true;
  size_t freeB = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  size_t big = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (freeB >= 50 * 1024 && big >= 24 * 1024) return true;
  why = "not enough free memory for a GitHub connection (free " + String(freeB / 1024) + " KB, largest block " +
        String(big / 1024) + " KB); will retry";
  return false;
}

bool chipMatches(const uint8_t* data, size_t len) {
#ifdef CONFIG_IDF_FIRMWARE_CHIP_ID
  if (len < 14 || data[0] != 0xE9) return false;
  return (uint16_t)(data[12] | (data[13] << 8)) == CONFIG_IDF_FIRMWARE_CHIP_ID;
#else
  return len > 0 && data[0] == 0xE9;
#endif
}

// One check: the latest tag from GitHub's redirect, and whether our board's file is in that release.
// Returns 200 (tag, url, page set), 404 (no release yet), an HTTP code, NO_MEMORY or a connection error (< 0).
int checkOnce(String& tag, String& url, String& page, String& why) {
  Lock tls(tlsMutex);  // one TLS connection at a time (Geo, Notify)
  if (!heapOk(why)) return NO_MEMORY;
  bool verify = psramFound();  // see secure()
  Get g;
  g.verify = verify;
  int code = g.run(LATEST_URL, nullptr, "/releases/tag/");
  if (code < 0) why = g.err;
  if (code >= 300 && code < 400 && g.location.length()) {
    page = g.location;
    tag = page.substring(page.indexOf("/releases/tag/") + 14);
    int q = tag.indexOf('?');
    if (q >= 0) tag = tag.substring(0, q);
    code = 200;
    g.close();  // one TLS connection at a time (heap on boards without PSRAM)
    // Is our board's file in that release? The download URL redirects to the asset host if so.
    if (Version::isNewer(tag.c_str(), FW_VERSION)) {
      Get a;
      a.verify = verify;
      int ac = a.run(String(DL_BASE) + tag + "/" + ASSET, nullptr, "://");
      if (ac < 0) why = a.err;
      if (ac >= 300 && ac < 400) url = String(DL_BASE) + tag + "/" + ASSET;
      else if (ac != 404) code = ac;  // couldn't tell: report it, retry later
    }
  } else if (code == 200) {
    code = 404;  // no redirect: the repo has no release yet
  }
  return code;
}

void runCheck() {
  int code = 0;
  bool ok = false;
  String msg, tag, url, page, why;
  // connection failures and short memory are often passing on a board without PSRAM: try again soon
  for (int t = 1; t <= TRIES; t++) {
    if (t > 1) {
      Serial.printf("[upd] check failed (%s), try %d of %d in %lu s\n", why.c_str(), t, TRIES, TRY_GAP_MS / 1000);
      setStatus("checking (try " + String(t) + " of " + String(TRIES) + ")");
      delay(TRY_GAP_MS);
    }
    tag = url = page = why = "";
    code = checkOnce(tag, url, page, why);
    if (code >= 0) break;  // an answer (or NO_MEMORY's -1000 < 0: retried too)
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
  } else if (code == NO_MEMORY) {
    msg = why;
  } else if (msg.isEmpty()) {
    msg = code < 0 ? "could not reach GitHub (" + (why.length() ? why : codeText(code)) + ")"
                   : "GitHub answered HTTP " + String(code);
  }
  Serial.printf("[upd] check: %s (running " FW_VERSION ")\n", msg.c_str());
  setStatus(msg);
  lastOk = ok;
}

// The work is in its own function: vTaskDelete never returns, so locals still in scope there (Strings,
// JsonDocuments) are never destroyed and leak their heap on every run.
void checkTask(void*) {
  runCheck();
  running = false;
  vTaskDelete(nullptr);
}

// One install attempt. Returns true if a failure is worth another try (connection, memory, download
// stopped), false on success or a failure that would repeat (wrong file, image check).
bool installOnce(const String& url, String& err) {
  Lock tls(tlsMutex);  // one TLS connection at a time (Geo, Notify)
  if (!heapOk(err)) return true;
  Get g;  // always verified: this downloads firmware
  int code = g.run(url, nullptr);  // github.com redirects to the asset host
  HTTPClient& http = *g.http;
  int total = http.getSize();
  bool retry = false;
  if (code != 200) {
    err = code < 0 && g.err.length() ? g.err : codeText(code);
    retry = code < 0;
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
        if (!http.connected() || millis() - lastData > 20000) {
          err = "download stopped";
          retry = true;
        } else delay(5);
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
  return err.length() && retry;
}

void runInstall() {
  String url;
  {
    Lock l(mtx);
    url = binUrl;
    progress = 0;
  }
  String err;
  Serial.printf("[upd] installing %s\n", url.c_str());
  for (int t = 1; t <= TRIES; t++) {
    if (t > 1) {
      Serial.printf("[upd] install failed (%s), try %d of %d in %lu s\n", err.c_str(), t, TRIES, TRY_GAP_MS / 1000);
      setStatus("installing (try " + String(t) + " of " + String(TRIES) + ")");
      {
        Lock l(mtx);
        progress = 0;
      }
      delay(TRY_GAP_MS);
    }
    err = "";
    if (!installOnce(url, err)) break;
  }
  if (err.isEmpty()) {
    Serial.println("[upd] installed, restarting");
    setStatus("installed, restarting");
    g_requestReboot = true;
  } else {
    Serial.printf("[upd] install failed: %s\n", err.c_str());
    setStatus("install failed: " + err);
    // tell someone: an install started from Home Assistant or a remote page fails silently otherwise
    String tag;
    {
      Lock l(mtx);
      tag = latest;
    }
    Notify::system("Update failed", "Installing firmware " + tag + " failed: " + err +
                   ". This unit still runs " FW_VERSION " (free heap " +
                   String(ESP.getFreeHeap() / 1024) + " KB, largest block " +
                   String(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024) + " KB).", 3, "warning");
    Lock l(mtx);
    progress = -1;
  }
}

void installTask(void*) {  // see checkTask
  runInstall();
  inst = false;
  running = false;
  vTaskDelete(nullptr);
}

void startTask(TaskFunction_t fn, const char* name) {
  running = true;
  if (xTaskCreatePinnedToCore(fn, name, 10240, nullptr, 1, nullptr, 0) != pdPASS) {
    running = false;
    inst = false;
    setStatus("could not start (largest free memory block " +
              String(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024) + " KB)");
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
                   "). Install it from the System tab under Firmware update, or from Home Assistant. Release notes: " + url,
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
  if (checkedEpoch) o["t"] = checkedEpoch;
  o["busy"] = (bool)running;
  o["installing"] = (bool)inst;
  if (progress >= 0) o["progress"] = progress;
}

}  // namespace FwUpdate
