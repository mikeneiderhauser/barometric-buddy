# CLAUDE.md: Barometric Buddy firmware

**Barometric Buddy** (name chosen 2026-12-16; repo folder is still `pressure-monitor`): stand-alone
ESP32-S3 barometric pressure monitor. It computes the pressure rate of change on the device,
alerts through configurable rules (ntfy, Home Assistant over MQTT, Discord, generic webhook), serves a
web dashboard and settings UI, and keeps history on internal flash. It replaces a Home Assistant
automation that alerted on fast pressure changes at a friend's house. Several units will be built and
deployed at other people's houses, so remote recovery (setup portal, OTA updates) matters.

README.md is the user-facing documentation: wiring, setup, HA, rule format, API. Keep it in sync.

## Status (handoff from claude.ai chat, 2026-12-16)

- Compiles cleanly (`-Wall -Wextra`, no warnings in `src/`). **First local build 2026-12-16** (S3 env)
  with status LED, CSV export and ntfy system messages: 1.387 MB flash (44% of the 3 MB slot), 16% RAM, against the registry versions
  (AsyncTCP 3.6.1, ESPAsyncWebServer 3.12.1, ArduinoJson 7.4.3, PubSubClient 2.8, BME280 lib 2.3.0) with
  no API changes needed. `esp32dev` compiles at 96.8% of its 1.5 MB slot (~49 KB free, with the update check),
  so new features hit that limit first.
- **Flashed and booting on Mike's S3 (2026-12-16):** PSRAM ring, BME280 @0x76, LED driver, setup AP and
  Wi-Fi scan confirmed over serial. Not yet tested: joining Wi-Fi, NTP, history/rate, rules, each notifier,
  LED patterns (RGB solder bridge still open), CSV export, OTA.
- Target board: ESP32-S3 **N16R8** (16 MB flash, 8 MB octal PSRAM). **Confirmed 2026-12-16** on Mike's
  test board with esptool: ESP32-S3 (QFN56) rev v0.2, embedded 8 MB PSRAM, 16 MB quad flash (Boya),
  CH343 USB-serial on COM6, MAC xx:xx:xx:59:15:cc, so device id `5915cc` (AP `BarometricBuddy-5915cc`, host `barobuddy-5915cc.local`).
  An N8R2 would boot-loop with the OPI PSRAM setting (README "Other boards" has the changes).
- Test board: ESP32-S3 with a **BME280** on I2C GPIO 8/9 (the same sensor as the old ESPHome unit,
  address 0x76). Also on hand: AHT20 + BMP280 combo board. BMP280-only is supported too.

## Tests

- `test/test_rules`: Unity tests for `src/RuleLogic.h` (fake clock). `test/test_calc`: `src/Calc.h`
  (sea level, `RateFit` least squares used by `History::computeRate`, tendency words used by the daily
  summary). Keep that logic in those plain-C++ headers and add a test for each behaviour change.
- On the board: `pio test -e esp32s3-n16r8 --upload-port COM6 --test-port COM6` (uploads a test image;
  re-flash the firmware afterwards). 30 tests passed 2026-12-16.
- `tools/device_test.py <ip> [--sim] [--auth PASS]`: HTTP checks against a running unit. Default is
  read-only plus guard checks (foreign Host, missing X-PM, bad /api/sim input). Run it after flashing.
- `pio test -e native` needs gcc; Mike's machine has none (installing MinGW would allow it). CI should run
  the native env.

## Hardware

- I2C: S3 SDA = GPIO 8, SCL = GPIO 9; classic ESP32 SDA = 21, SCL = 22. Sensor on 3V3 (Mike powers the
  S3 test board's BME280 from 3V3). Pins come from build flags, defaults in `src/Shared.h`.
- S3: avoid GPIO 35–37 (octal PSRAM), 0/3/45/46 (strapping), 19/20 (native USB).
- Classic ESP32: avoid GPIO 6–11 (flash), 0/2/5/12/15 (strapping), 34–39 (input only).
- Status LED: S3 WS2812 on GPIO 48 (Mike's board needs the "RGB" solder bridge closed; open as of
  2026-12-16), classic ESP32 plain LED on GPIO 2. `Led::pinAllowed` lists the pins the UI may pick.
- GPIO 0 (BOOT) held 6 s while running = factory reset.
- Serial logs: UART ("COM") USB port at 115200 (`ARDUINO_USB_CDC_ON_BOOT=0`).

## Build / flash (Windows dev machine)

- **Framework decision (2026-12-16): stay on Arduino** (3.x on IDF 5.x). Use IDF APIs directly where they're
  better (esp-mqtt, cert bundle, NVS). Only consider `framework = arduino, espidf` for a concrete need such as
  OTA rollback or the classic ESP32 not fitting 1.5 MB.
- **Set `PLATFORMIO_OFFLINE=1` for builds.** Mike's penv has a stale `platformio 6.2.0` dist-info next to the
  `pioarduino-core 6.1.19` the platform wants; the platform's penv check then reinstalls the fork from GitHub
  on every build, which fails when GitHub is unreachable (Claude's sandbox) and slows every build.
  Don't uninstall the stale entry (it shares files with the fork).
- When redirecting pio/esptool output to a file, set `PYTHONIOENCODING=utf-8` or esptool's progress bar
  crashes the output thread (cp1252) and the upload hangs.
- Board is on COM6 (CH343). To read the boot log without an interactive monitor: open the port at 115200,
  pulse RTS (EN) with DTR low, read for ~25 s.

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
  `partitions_4mb.csv`. **Don't build it unless Mike asks, or as part of pushing to GitHub** (CI should build
  both envs then). Compiles (2026-12-16) at 96.8% of the 1.5 MB app slot; never flashed to a board.
- Per-board build flags: `I2C_SDA_PIN`, `I2C_SCL_PIN`, `BOARD_MODEL` (HA device model), `FW_ENV`
  (shown in the UI). OTA rejects an image whose header chip id doesn't match the running chip.

Build scripts follow Mike's net2rf-led repo (github.com/mikeneiderhauser/net2rf-led). Look there for
conventions and reference implementations:
- `tools/version.py`: `FW_VERSION` from `git describe` (`0.0.0-dev` without commits)
- `tools/embed_ui.py`: gzips `web/index.html` and `docs/openapi.yaml` into `src/web_ui.h`. **Edit `web/index.html`, never `web_ui.h`.**
- `tools/merge_factory.py`: builds `firmware.factory.bin`
- Platform is pinned to pioarduino `55.03.38-1`, same as net2rf-led.
- **No default notification topics in any build** (Mike's decision 2026-12-16: a shared topic is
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
| `History.*` | 48 h RAM ring (PSRAM; 24 h in heap without PSRAM) + per-UTC-day files `/h/<day>.bin` on LittleFS; least-squares rate |
| `AlertEngine.*` | runs the rules each minute; the state machine itself (hysteresis, hold, cooldown, reminders, cleared) is plain C++ in `RuleLogic.h`, unit-tested in `test/test_rules`. Also the rule simulation (`simStart`/`simStop`, `/api/sim`): fake inputs for the rules only, events flagged `simulated` ("[SIM]" titles), rule state reset at start/end, expires (≤ 120 min) |
| `Notify.*` | FreeRTOS task + queue sending ntfy (JSON publish), Discord, webhook with retries (no retry on 4xx except 429). `AlertKind::System` = device messages (`Notify::system`) to ntfy (system topic) and HA (event type `system`, published 5 s after discovery so the entity exists), triggered from `main.cpp` `systemMessages()`: startup/update (last fw in NVS `pm/fw`), warm-up done, sensor lost/back |
| `MqttHA.*` | PubSubClient; HA discovery, retained state JSON, event entity; **main loop only** |
| `Led.*` | status LED task (WS2812 via `rgbLedWrite`, or PWM); state priority OTA > alert > sensor fault > approaching > AP > connecting > normal; reads AlertEngine's lock-free LED summary |
| `Net.*` | Wi-Fi scan runs in the main loop with cached results (`Net::requestScan`/`scanJson`); AP mode is always AP+STA so scanning doesn't switch modes. STA + fallback AP `BarometricBuddy-<id>` with captive DNS, mDNS `barobuddy-<id>.local`, NTP |
| `WebUI.*` | ESPAsyncWebServer: `/`, `/api/*`, `/update` (OTA); basic auth user `admin` (optional, not enforced). `guard(r, changes)` on every settings/action endpoint: Host must be ours (DNS rebinding) and POSTs need the `X-PM` header (CSRF; the page's `api()` adds it). `/api/export.csv` and `/api/file` stream via `beginChunkedResponse` (fsMutex per chunk). File browser `/api/files`, `/api/file` (`/config.json` is generated, secrets only with an admin password), `/api/file/delete` (only `/h/*.bin`). `/api/history` capped at 31 days (AsyncTCP task watchdog) |
| `Peers.*` | Other units on the LAN (after net2rf-led peers, simplified): JSON heartbeat broadcast on UDP 42424 every 30 s (hello on connect, answered at once) with live readings; online < 90 s, forgotten after 10 min, max 16; `/api/peers`. mDNS also advertises `_barobuddy._tcp` (TXT id, fw). No alert dedupe (yet) |
| `FwUpdate.*` | Daily GitHub release check + one-click install (see open item 5); task like Geo |
| `Geo.*` | Wi-Fi geolocation: after Wi-Fi + 20 s, weekly, or `/api/geo`. BSSIDs from `Net::geoAps` (scan cache, `_nomap` skipped) → BeaconDB (`considerIp:false`, then IP fallback on 404) → Open-Meteo elevation, in a short-lived task. Sets `cfg.altitudeM` when `cfg.altAuto` and accuracy ≤ 2 km (never from the IP fallback). Result kept in NVS `geo`. With any location (IP one too) it also fetches Open-Meteo current `pressure_msl` / `surface_pressure` every 30 min (`geo.wx` in status; dashboard shows the difference to the sensor's sea-level value) |
| `Config.*` | `AppConfig` + alert rules, JSON in `/config.json` on LittleFS |
| `web/index.html` | single-page UI, tabs: Dashboard; Rules; Connections (test button, ntfy, HA, Discord, webhook); System (status, Wi-Fi with scan list, Device, Status LED, CSV export, OTA, maintenance). Settings are three `form.cfg` forms, each POSTs only its own keys |

Partitions: `partitions.csv` (S3, 16 MB) 2 × 3 MB app (OTA) + ~9.9 MB LittleFS labelled `spiffs`;
`partitions_4mb.csv` (classic ESP32) 2 × 1.5 MB app + 896 KB LittleFS.

### Concurrency rules
- Async web handlers run in the AsyncTCP task; the main loop does sampling, MQTT and flushing; Notify has its own task.
- `cfgMutex` guards `cfg` String/vector fields; copy them under the lock and don't hold it across I/O.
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
- Rule types `rate`, `level` (sea-level pressure), `temp` (°C), `hum` (%) — `AlertRule::isLevel` + `metric`
  (0/1/2). `hold` (minutes): AlertEngine keeps `pendingSince` and only fires once the condition held that
  long; status `rules[].pending`. Status `tend3h` = 3-hour change (rate over 180 min × 3), worded in the UI.
- Daily summary: `cfg.summaryOn` / `summaryHour` (local), `main.cpp` `dailySummary()` from `History::stats`
  over the RAM ring; `AlertKind::Summary` → ntfy alert topic (priority 2), Discord, webhook; not HA.
- Login lockout: 5 wrong basic-auth passwords per client IP → 429 + Retry-After for 30 s (`WebUI.cpp`
  `passwordOk` / `lockedFor`, AsyncTCP task only). `/api/docs` = Swagger UI from unpkg over
  `/api/openapi.yaml`, which `tools/embed_ui.py` embeds from `docs/openapi.yaml`. **Keep `docs/openapi.yaml`
  in sync with the API.**
- Level rules use sea-level pressure (`cfg.altitudeM`); rate is the same for station or sea level.
- Times are UTC epoch. Before NTP syncs, `main.cpp` keeps 1-minute records against uptime (`preSync`,
  24 h cap, 6 h without PSRAM) and backfills them with real times at sync; rate and alerts start then.
- Setup AP is WPA2: `cfg.apPass` (key `apPass`, secret-style), default `DEFAULT_AP_PASS` ("barobuddy",
  override in `platformio_local.ini`). Admin password stays optional (Mike's decision 2026-12-16).
- `cfg.flushMin` (1–60, default 5): history RAM → flash interval. `cfg.tempF`: Fahrenheit first (both
  units always shown). `cfg.geo` / `cfg.altAuto`: location lookup and altitude-from-location.
- Main loop is on the task watchdog (30 s, `enableLoopWDT`); MQTT reconnect backs off 15 s → 5 min.
- NTP: `cfg.ntpServer` (default pool.ntp.org) + time.google.com / time.nist.gov fallbacks, applied by
  `Net::applyTimezone()` (also on settings change). "Started" waits for the clock, max 30 s after Wi-Fi.

## Open items / ideas (not started)

1. **Hardware bring-up and test** (above). Check `formatLocalTime`/TZ, the captive portal on iOS and
   Android, OTA, and the ntfy TLS (`setInsecure`) path.
2. **Multiple units on one LAN**: peers list done (2026-12-16, `Peers.*`). Still optional: dedupe
   alerts (lowest online device id sends a combined alert, others suppress while it's alive), like
   net2rf-led's lowest-id election.
3. GitHub: remote `origin` = github.com/mikeneiderhauser/barometirc-buddy (repo name as created, with the
   typo). `.github/workflows/build.yml`: native unit tests, both envs, release with
   `barobuddy-<env>.bin` / `.factory.bin` on `v*` tags. Not run yet as of 2026-12-16 (native test env
   untested anywhere).
4. Web flasher page (like net2rf-led `flasher/`, ESP Web Tools manifest) for flashing units from a browser.
5. **Firmware update check**: done 2026-12-16 (`FwUpdate.*`, `Version.h`, `test/test_version`). Daily
   (`cfg.updCheck`, key `updChk`) GET `api.github.com/repos/UPDATE_REPO/releases/latest`; newer tag →
   one ntfy/HA system message per release (NVS `pm/updSeen`) + dashboard banner; Install button →
   `/api/update/install` streams `barobuddy-<FW_ENV>.bin` into `Update`. TLS verified: IDF CA bundle
   (`x509_crt_bundle`, ~69 KB) on S3, pinned roots `src/update_ca.h` on classic (`-DUPDATE_PINNED_CA`,
   bundle doesn't fit). Untagged builds never offer updates. Install path not tested yet (needs a release).
6. Ideas from net2rf-led: boot/reset history list, crash backtrace (`/api/crash`), heap/task stack view.
   (API docs and login lockout done 2026-12-16.) Also from the idea list, not chosen yet: OTA rollback,
   heartbeat/"still alive" message, notification quiet hours.
7. Optional: Pushover destination, CA-bundle TLS verification.

## Notes on Mike's preferences
- Cheap BOM for a handful of units, mounted in 3D-printed enclosures.
- Wants Home Assistant integration kept, but the device must work without HA.
- Prefers features as configurable options in the web UI over separate firmware builds.
