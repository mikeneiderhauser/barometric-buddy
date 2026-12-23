# CLAUDE.md: Barometric Buddy firmware

**Barometric Buddy** (name chosen 2026-12-16; repo folder is still `pressure-monitor`): stand-alone
ESP32-S3 barometric pressure monitor. It computes the pressure rate of change on the device,
alerts through configurable rules (ntfy, Home Assistant over MQTT, Discord, generic webhook), serves a
web dashboard and settings UI, and keeps history on internal flash. It replaces a Home Assistant
automation. Units get deployed at other people's houses, so remote recovery (setup portal, OTA updates,
update check) matters.

README.md is the user-facing documentation: wiring, setup, HA, rule format, API. Keep it in sync.
CHANGELOG.md: add a `## vX.Y.Z` section before tagging; the release workflow copies it into the GitHub release.
`docs/quick-start.md` is the short setup guide for whoever installs a unit (linked from the README, the
flasher page and release notes); keep it short and in step with the UI.

Personal and machine-specific notes (the maintainer's board, serial port, dev-machine quirks,
preferences) live in **CLAUDE.local.md**, which is git-ignored and loaded alongside this file. Keep
this file free of personal details: no addresses, MACs, IPs, names of people or places.

## Status (2026-12-16)

- Compiles cleanly (`-Wall -Wextra`, no warnings in `src/`) against the registry versions (AsyncTCP 3.6.1,
  ESPAsyncWebServer 3.12.1, ArduinoJson 7.4.3, PubSubClient 2.8, BME280 lib 2.3.0). S3: ~49% of the 3 MB
  app slot. `esp32dev`: 86% of its 1.75 MB slot (~245 KB free), so new features hit that limit first.
- Running on an ESP32-S3 N16R8 test board with a BME280. An N8R2 would boot-loop with the OPI PSRAM
  setting (README "Other boards" has the changes).

## Tests

- `test/test_rules`: Unity tests for `src/RuleLogic.h` (fake clock). `test/test_calc`: `src/Calc.h`
  (sea level, `RateFit` least squares used by `History::computeRate`, tendency words used by the daily
  summary). Keep that logic in those plain-C++ headers and add a test for each behaviour change.
- `test/test_version`: `src/Version.h` (update check version comparison).
- `test/test_improv`: `src/ImprovProto.h` (Improv Wi-Fi serial framing).
- On the board: `pio test -e esp32s3-n16r8 --upload-port <port> --test-port <port>` (uploads a test image;
  re-flash the firmware afterwards).
- `tools/device_test.py [host] [--sim] [--auth PASS]` (host defaults to `$BAROBUDDY_HOST`): HTTP checks against a running unit. Default is
  read-only plus guard checks (foreign Host, missing X-PM, bad /api/sim input). Run it after flashing.
- `pio test -e native` needs gcc (MinGW on Windows); CI runs it.

## Hardware

- I2C: S3 SDA = GPIO 8, SCL = GPIO 9; classic ESP32 SDA = 21, SCL = 22. Sensor on 3V3. Pins come from build flags, defaults in `src/Shared.h`.
- S3: avoid GPIO 35–37 (octal PSRAM), 0/3/45/46 (strapping), 19/20 (native USB).
- Classic ESP32: avoid GPIO 6–11 (flash), 0/2/5/12/15 (strapping), 34–39 (input only).
- Status LED: S3 WS2812 on GPIO 48 (some boards need an "RGB" solder bridge closed), classic ESP32 plain LED on GPIO 2. `Led::pinAllowed` lists the pins the UI may pick.
- GPIO 0 (BOOT) held 6 s while running = factory reset.
- Serial logs: UART ("COM") USB port at 115200 (`ARDUINO_USB_CDC_ON_BOOT=0`).

## Build / flash

- **Framework decision (2026-12-16): stay on Arduino** (3.x on IDF 5.x). Use IDF APIs directly where they're
  better (esp-mqtt, cert bundle, NVS). Only consider `framework = arduino, espidf` for a concrete need such as
  OTA rollback or the classic ESP32 not fitting its 1.75 MB slot.
- Machine-specific build settings (environment variables, serial port) are in CLAUDE.local.md.

```
pio run                      # build
pio run -t upload            # flash over USB
pio device monitor           # serial logs
```
Outputs in `.pio/build/<env>/`: `firmware.bin` (OTA upload via web UI) and
`firmware.factory.bin` (flash at 0x0; the merge script uses 0x1000 for the bootloader on classic ESP32).

Targets (`platformio.ini`; shared settings in `[env]` / `[common]`):
- `esp32s3-n16r8`: main target, the only one in `default_envs`.
- Board settings live in `[s3]` / `[classic]` (envs use `extends`).
- `esp32dev`: classic ESP32 devkit (the old ESPHome unit's board), 4 MB flash, no PSRAM, I2C on GPIO 21/22,
  `partitions_4mb.csv`. CI builds it on every push. 86% of the 1.75 MB app slot; never flashed to a board.
- Per-board build flags: `I2C_SDA_PIN`, `I2C_SCL_PIN`, `BOARD_MODEL` (HA device model), `FW_ENV`
  (shown in the UI). OTA rejects an image whose header chip id doesn't match the running chip.

Build scripts follow the maintainer's net2rf-led repo (github.com/mikeneiderhauser/net2rf-led). Look there for
conventions and reference implementations:
- `tools/version.py`: `FW_VERSION` from `git describe` (`0.0.0-dev` without commits)
- `tools/embed_ui.py`: gzips `web/index.html` and `docs/openapi.yaml` into `src/web_ui.h`. **Edit `web/index.html`, never `web_ui.h`.**
- `tools/merge_factory.py`: builds `firmware.factory.bin`
- Platform is pinned to pioarduino `55.03.38-1`, same as net2rf-led.
- **No default notification topics in any build** (decision 2026-12-16: a shared topic is
  dangerous and messages carry IP info). ntfy starts disabled with empty topic and system topic; units
  are configured in the UI or via `POST /api/config`. The `DEFAULT_NTFY_TOPIC` / `DEFAULT_NTFY_SYS_TOPIC`
  build flags and the `-clean` envs were removed. Don't reintroduce pre-filled topics.
- `cfg.hideNet` (key `hideNet`, default true): no IP / RSSI in notification text, ntfy `click` uses
  `barobuddy-<id>.local`. Dashboard temperature chart has a °C/°F toggle stored in browser localStorage
  (`bbChartUnit`), overriding `cfg.tempF` for the chart only.
- `[local] build_flags` hook (git-ignored `platformio_local.ini`) remains for per-machine flags such as
  `DEFAULT_AP_PASS`.
- Default rules ("Rising fast" / "Falling fast", 1.5 mbar/hr) use priority 5; rules added in the UI start at 4.

## Architecture

| File | Role |
|---|---|
| `main.cpp` | setup/loop; samples every 10 s, 1-minute averages → History → AlertEngine → MQTT state |
| `Sensors.*` | detect + read BME280 / AHT20+BMP280 / BMP280 (chip ID 0x60 vs 0x58 tells BME from BMP) |
| `History.*` | 48 h RAM ring (PSRAM; 400 min in heap without PSRAM, enough for 6 h rule windows; charts and `stats` read older minutes from flash) + per-UTC-day files `/h/<day>.bin` on LittleFS; least-squares rate. Prune: retention daily, and after any failed flush or with the file system over 90 % (oldest first, down to yesterday, never today: ESPHome-switched units have a 60 KB file system, about two days) |
| `AlertEngine.*` | runs the rules each minute; the state machine itself (hysteresis, hold, cooldown, reminders, cleared) is plain C++ in `RuleLogic.h`, unit-tested in `test/test_rules`. Also the rule simulation (`simStart`/`simStop`, `/api/sim`): fake inputs for the rules only, events flagged `simulated` ("[SIM]" titles), rule state reset at start/end, expires (≤ 120 min) |
| `Notify.*` | FreeRTOS task + queue sending ntfy (JSON publish), Discord, webhook with retries (no retry on 4xx except 429). `AlertKind::System` = device messages (`Notify::system`) to ntfy (system topic) and HA (event type `system`, published 5 s after discovery so the entity exists), triggered from `main.cpp` `systemMessages()`: startup/update (last fw in NVS `pm/fw`), warm-up done, sensor lost/back |
| `EventLog.*` | Recent notifications: the Notify task adds every event it handled (incl. system messages without a destination and "no Wi-Fi") with each destination's result; RAM deque newest first, 50 (25 without PSRAM), saved to `/events.json` after each add (own mutex, never nested with fsMutex). `GET /api/events`, `POST /api/events/clear`, status `evSeq`; dashboard card "Recent notifications"; cleared by factory reset |
| `MqttHA.*` | PubSubClient; HA discovery, retained state JSON, event entity; **main loop only**. Diagnostic sensors IP / MAC / Wi-Fi signal (in the state JSON) and the device's MAC `connections`. Update entity `Firmware` (state `<base>/update`, from `FwUpdate::statusJson`; Install publishes `install` to `<base>/cmd` → `FwUpdate::requestInstall`;
a refusal sends an "Update not started" system message). Diagnostic sensor `Update check` on `<base>/update_check` (plain text; HA's update entity rejects unknown keys in its JSON), and
button `Check for updates` (`check` on `<base>/cmd`, with haCtl). With `cfg.haCtl` (key `haCtl`, default on): config entities altitude, altitude from location, pressure offset, Restart, and per rule on/off, threshold, priority, window; state `<base>/settings`, commands `<base>/set/...` copied in the callback and applied in loop through `ConfigStore::fromJson` (same limits as the web UI). Rule entity sets follow the rules (signature check every 5 s re-announces); announced rule ids kept in NVS `pm/haRules` so deleted rules' entities get cleared. Dashboard template `docs/dashboards/barometric-buddy.yaml`. All discovery publishes go through `pub()`: a stalled socket blocks `NetworkClient::write` up to 10 s per message, so after one failure the batch stops and loop() reconnects (a v0.1.6 unit hit the 30 s loop watchdog this way); each sent message feeds the loop WDT |
| `Led.*` | status LED task (WS2812 via `rgbLedWrite`, or PWM); state priority OTA > alert > sensor fault > approaching > AP > connecting > normal; reads AlertEngine's lock-free LED summary |
| `Net.*` | Wi-Fi scan runs in the main loop with cached results (`Net::requestScan`/`scanJson`); AP mode is always AP+STA so scanning doesn't switch modes. STA + fallback AP `BarometricBuddy-<id>` with captive DNS, mDNS `barobuddy-<id>.local`, NTP |
| `WebUI.*` | ESPAsyncWebServer: `/`, `/api/*`, `/update` (OTA); basic auth user `admin` (optional, not enforced). `guard(r, changes)` on every settings/action endpoint: Host must be ours (DNS rebinding) and POSTs need the `X-PM` header (CSRF; the page's `api()` adds it). `/api/export.csv` and `/api/file` stream via `beginChunkedResponse` (fsMutex per chunk). File browser `/api/files`, `/api/file` (`/config.json` is generated, secrets only with an admin password), `/api/file/delete` (only `/h/*.bin`). `/api/history` capped at 31 days (AsyncTCP task watchdog). Crash report: `/api/crash` (core dump summary: task, backtrace, panic reason, crashing build's `elfSha`), `/api/crash/dump` (raw, register before `/api/crash`: routes match by prefix), `/api/crash/clear`; System tab card "Last crash". `/api/partitions`: partition list, running slot, `layout` (`esphome` / `barobuddy-4mb` / `other`). Decode with the release's `barobuddy-<env>.elf` (attached since 0.1.7): `esp-coredump --chip <chip> info_corefile --core-format raw -c dump <elf>`, or `--save-core core.elf` + `xtensa-*-elf-gdb -batch -ex "thread apply all bt"` |
| `Improv.*` | Improv Wi-Fi over the UART (main loop): ESP Web Tools' "Connect to Wi-Fi" after an install, or `tools/improv.py` without a browser. Device info, state, scan list (Net's cache), Wi-Fi settings: `Net::useWifi` tries them unsaved, success = `Net::ready()` on that SSID within 25 s, then saved to cfg; failure goes back to the saved network (or `Net::forgetWifi`). Framing in plain-C++ `ImprovProto.h`, frames end with `\n` like ESPHome's |
| `Peers.*` | Other units on the LAN (after net2rf-led peers, simplified): JSON heartbeat broadcast on UDP 42424 every 30 s (hello on connect, answered at once) with live readings; online < 90 s, forgotten after 10 min, max 16; `/api/peers`. mDNS also advertises `_barobuddy._tcp` (TXT id, fw). No alert dedupe (yet) |
| `FwUpdate.*` | Daily GitHub release check + one-click install (see open item 5); task like Geo |
| `Geo.*` | Wi-Fi geolocation: after Wi-Fi + 20 s, weekly, or `/api/geo`. BSSIDs from `Net::geoAps` (scan cache, `_nomap` skipped) → BeaconDB (`considerIp:false`, then IP fallback on 404) → Open-Meteo elevation, in a short-lived task. Sets `cfg.altitudeM` when `cfg.altAuto` and accuracy ≤ 2 km (never from the IP fallback). Result kept in NVS `geo`. With any location (IP one too) it also fetches Open-Meteo current `pressure_msl` / `surface_pressure` every 30 min (`geo.wx` in status; dashboard shows the difference to the sensor's sea-level value) |
| `Config.*` | `AppConfig` + alert rules, JSON in `/config.json` on LittleFS |
| `web/index.html` | single-page UI, tabs: Dashboard; Rules; Connections (test button, ntfy, HA, Discord, webhook); System (status, Wi-Fi with scan list, Device, Status LED, CSV export, OTA, maintenance). Settings are three `form.cfg` forms, each POSTs only its own keys |

Partitions: `partitions.csv` (S3, 16 MB) 2 × 3 MB app (OTA) + ~9.9 MB LittleFS labelled `spiffs`;
`partitions_4mb.csv` (classic ESP32) 2 × 1.75 MB app + 384 KB LittleFS (grown 2026-12-16 from 1.5 MB slots,
which the firmware had filled to 96.8%; OTA kept on purpose so remote units stay updatable). Changing a
partition table needs a USB flash of `firmware.factory.bin`; web/OTA updates can't change it.

### Concurrency rules
- Async web handlers run in the AsyncTCP task; the main loop does sampling, MQTT and flushing; Notify has its own task.
- `cfgMutex` guards `cfg` String/vector fields; copy them under the lock and don't hold it across I/O.
- `tlsMutex`: one TLS connection at a time (FwUpdate, Geo, Notify https); outermost lock. Without PSRAM FwUpdate
  also skips GitHub when free heap < 50 KB or the largest block < 24 KB (`heapOk`), and Geo's weather fetch runs every 3 h.
- `fsMutex` guards every LittleFS access. History has its own data mutex. Lock order when nesting:
  fs → data, and AlertEngine's mutex → cfg. Never take cfg and then fs.
- PubSubClient isn't thread-safe: other tasks hand events to MqttHA through its queue.
- Settings changes set `g_requestReconfigure` (timezone, MQTT reconnect); Wi-Fi or sensor-type changes set
  `g_requestReboot`. The main loop acts on both flags.

### Config / API conventions
- Branding: `PRODUCT_NAME`, `AP_PREFIX`, `HOST_PREFIX`, `MQTT_PREFIX` ("barobuddy") in `src/Shared.h`.
  On connect MqttHA clears the retained discovery/state topics of `OLD_MQTT_PREFIX` ("pressuremon").
  A saved device name "Pressure Monitor" or MQTT base `pressuremon/<id>` (old defaults) become the new ones.
- Onboarding name: while `cfg.setupDone` is false, Net adds the delegated mDNS host `barobuddy.local`
  (IDF `mdns_delegate_hostname_add`). The first `/api/config` POST over the STA side (not the AP) sets
  it; factory reset clears it; configs without the key count as set up if Wi-Fi is saved.
- Short JSON keys (see `ConfigStore::toJson`). Secrets (`adminPass`, `wpass`, `ntfyToken`, `mqttPass`,
  `discUrl`): GET returns "" plus a `_has` map; POST "" keeps the saved value, "-" clears it.
- Alert rules: `cfg.rules` (max 12). Format is in README "Alert rules". Rule ids are stable keys
  for AlertEngine state; `ConfigStore::setRules` assigns missing or duplicate ids.
- Rate = least-squares slope in mbar/hr over the rule's window; needs ≥5 points and 80% window coverage.
- Rule types `rate`, `level` (sea-level pressure), `local` (station pressure, as read), `temp` (°C), `hum` (%) —
  `AlertRule::isLevel` + `metric` (0 sea level, 1 temp, 2 hum, 3 local). `hold` (minutes): AlertEngine keeps `pendingSince` and only fires once the condition held that
  long; status `rules[].pending`. Status `tend3h` = 3-hour change (rate over 180 min × 3), worded in the UI.
- Daily summary: `cfg.summaryOn` / `summaryHour` (local), `main.cpp` `dailySummary()` from `History::stats`
  over the RAM ring; `AlertKind::Summary` → ntfy alert topic (priority 2), Discord, webhook; not HA.
- Login lockout: 5 wrong basic-auth passwords per client IP → 429 + Retry-After for 30 s (`WebUI.cpp`
  `passwordOk` / `lockedFor`, AsyncTCP task only). `/api/docs` = Swagger UI from unpkg over
  `/api/openapi.yaml`, which `tools/embed_ui.py` embeds from `docs/openapi.yaml`. **Keep `docs/openapi.yaml`
  in sync with the API.**
- `level` rules use sea-level pressure (`cfg.altitudeM`), `local` rules the station pressure; rate is the same for both.
  `cfg.pressOffset` (key `pOff`, ±50 mbar) is added to the sensor's pressure in `main.cpp` `sample()`, before
  sea level, history and rules. The HA dashboard template shows local pressure first.
- Switch from ESPHome (`docs/migrate-from-esphome.md`): an ESPHome button writes NVS namespace `bbseed`
  (`ssid`, `pass`, `mqtt_host`, `mqtt_port`, `mqtt_user`, `mqtt_pass`) and runs `ota.http_request.flash` with
  the release `.bin` + `.bin.md5`. `main.cpp` `adoptHandover()` uses it only when no Wi-Fi is saved (turns
  MQTT on) and erases it. `confirmFirmware()` marks a `PENDING_VERIFY` image valid once on Wi-Fi 60 s after
  boot (ESPHome's bootloader has rollback on). The unit keeps ESPHome's partition table: 60 KB `spiffs`.
  The ESPHome config needs `http_request: buffer_size_rx: 4096` / `buffer_size_tx: 2048`: GitHub's redirect
  (~1 KB Location) overflows the 512-byte defaults ("HTTP_CLIENT: Out of buffer"). First real switch done
  2026-12-18 (ESPHome 2026.11.3, Arduino on IDF 5.5.6, classic ESP32 rev 3.0): the first time `esp32dev` ran
  on hardware.
- Times are UTC epoch. Before NTP syncs, `main.cpp` keeps 1-minute records against uptime (`preSync`,
  24 h cap, 6 h without PSRAM) and backfills them with real times at sync; rate and alerts start then.
- Setup AP is WPA2: `cfg.apPass` (key `apPass`, secret-style), default `DEFAULT_AP_PASS` ("barobuddy",
  override in `platformio_local.ini`). Admin password stays optional (decision 2026-12-16).
- `cfg.flushMin` (1–60, default 5): history RAM → flash interval. `cfg.tempF`: Fahrenheit first (both
  units always shown). `cfg.geo` / `cfg.altAuto`: location lookup and altitude-from-location.
- Main loop is on the task watchdog (30 s, `enableLoopWDT`); MQTT reconnect backs off 15 s → 5 min.
- Static IP: `cfg.ipStatic` + `ipAddr`/`ipGw`/`ipMask`/`ipDns1`/`ipDns2` (keys `ipStatic`, `sIp`, `sGw`, `sMask`,
  `sDns1`, `sDns2`; a change reboots). `Net::applyIpConfig` before `WiFi.begin`; empty DNS = gateway. If
  `primeDns`'s lookup fails with it, Net switches to DHCP until restart (status `ipMode`), so a typo can't
  strand a remote unit. Status also has `gw`/`mask`/`dns` for the UI's "Use current address".
- NTP: `cfg.ntpServer` (default pool.ntp.org) + time.google.com / time.nist.gov fallbacks, applied by
  `Net::applyTimezone()` (also on settings change). "Started" waits for the clock, max 30 s after Wi-Fi.

## Open items / ideas (not started)

1. **Hardware test** (what's been tested is in CLAUDE.local.md). Check `formatLocalTime`/TZ, the captive portal on iOS and
   Android, OTA, and the ntfy TLS (`setInsecure`) path.
2. **Multiple units on one LAN**: peers list done (2026-12-16, `Peers.*`). Still optional: dedupe
   alerts (lowest online device id sends a combined alert, others suppress while it's alive), like
   net2rf-led's lowest-id election.
3. GitHub: remote `origin` = github.com/mikeneiderhauser/barometric-buddy (renamed 2026-12-16
   from the misspelled `barometirc-buddy`; GitHub redirects the old name, and the update check follows
   redirects). `UPDATE_REPO` in `src/Shared.h` must match. The repo uses **SHA-256 object IDs** (created that way on GitHub;
   the local repo was converted 2026-12-16), so `actions/checkout` doesn't work: the workflow checks out
   with plain git (`git init --object-format=sha256` + fetch). Older git clients and some tools can't
   clone it. `.github/workflows/build.yml`: native unit tests, both
   envs, release with `barobuddy-<env>.bin` / `.factory.bin` on `v*` tags.
4. **Web flasher**: done 2026-12-16. `flasher/index.html` + `manifest.json` (ESP Web Tools; ESP32-S3 →
   `barobuddy-esp32s3-n16r8.factory.bin`, ESP32 → `barobuddy-esp32dev.factory.bin`), deployed to GitHub
   Pages by the `pages` job on `v*` tags (needs Settings → Pages → Source: GitHub Actions). Release builds
   set `FW_VERSION` to the tag. Actions are on the Node 24 majors (setup-python@v7, cache@v6,
   upload-artifact@v7, download-artifact@v8, softprops@v3, pages v5).
5. **Firmware update check**: done 2026-12-16 (`FwUpdate.*`, `Version.h`, `test/test_version`). Daily
   (`cfg.updCheck`, key `updChk`) GET `github.com/UPDATE_REPO/releases/latest` and read the tag from its redirect to `/releases/tag/<tag>` (since 0.1.6; the API's ~15 KB release JSON failed with IncompleteInput on a classic ESP32 short of heap), then check the asset's download URL redirects (404 = not in that release); newer tag →
   one ntfy/HA system message per release (NVS `pm/updSeen`) + dashboard banner; `Get::explain` turns HTTPClient's catch-all "connection refused" into DNS failure / mbedTLS error /
   no connection plus the largest internal heap block (status `heapMax` too); a failed install sends an "Update failed"
   system message (reason, free heap, largest block); Install button →
   `/api/update/install` streams `barobuddy-<FW_ENV>.bin` into `Update`. TLS verified against the IDF CA bundle
   (`x509_crt_bundle`, ~69 KB) on both boards, except the check without PSRAM (0.1.12: `setInsecure`; the chain
   verify's RSA work often failed on a fragmented classic-ESP32 heap with "X509 - A fatal error"; the install
   stays verified). Check and install retry connection / memory failures (`TRIES` 3, 20 s apart); `-DUPDATE_PINNED_CA` switches to the pinned roots in
   `src/update_ca.h` (opt-in, for a board short of flash; regenerate from certifi if GitHub changes CA). Untagged builds never offer updates. Install tested end to end 2026-12-16 (0.0.9 → v0.1.0).
   `FwUpdate.cpp` `Get` follows redirects itself with a new `WiFiClientSecure` per hop: the core's client
   loses the CA bundle after its first connection ("No CA Chain is set"), so HTTPClient's own redirect
   following fails (downloads redirect to release-assets.githubusercontent.com). The release JSON is read
   whole (`getString`) before parsing; parsing from the TLS stream gave IncompleteInput. **v0.1.0 has both
   bugs**: it can't see later releases, so a unit on 0.1.0 needs one USB or browser-flasher install.
6. Ideas from net2rf-led: boot/reset history list, crash backtrace (`/api/crash`), heap/task stack view.
   (API docs and login lockout done 2026-12-16.) Also from the idea list, not chosen yet: OTA rollback,
   heartbeat/"still alive" message, notification quiet hours.
7. Optional: Pushover destination, CA-bundle TLS verification.
