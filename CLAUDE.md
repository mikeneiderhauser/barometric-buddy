# CLAUDE.md: Pressure Monitor firmware

Stand-alone ESP32-S3 barometric pressure monitor. It computes the pressure rate of change on the device,
alerts through configurable rules (ntfy, Home Assistant over MQTT, Discord, generic webhook), serves a
web dashboard and settings UI, and keeps history on internal flash. It replaces a Home Assistant
automation that alerted on fast pressure changes at a friend's house. Several units will be built and
deployed at other people's houses, so remote recovery (setup portal, OTA updates) matters.

README.md is the user-facing documentation: wiring, setup, HA, rule format, API. Keep it in sync.

## Status (handoff from claude.ai chat, 2026-12-16)

- Compiles cleanly (`-Wall -Wextra`, no warnings in `src/`). **First local build 2026-12-16** (S3 env)
  with status LED, CSV export and ntfy system messages: 1.387 MB flash (44% of the 3 MB slot), 16% RAM, against the registry versions
  (AsyncTCP 3.6.1, ESPAsyncWebServer 3.12.1, ArduinoJson 7.4.3, PubSubClient 2.8, BME280 lib 2.3.0) with
  no API changes needed. `esp32dev` not compiled yet (1.5 MB slot).
- **Flashed and booting on Mike's S3 (2026-12-16):** PSRAM ring, BME280 @0x76, LED driver, setup AP and
  Wi-Fi scan confirmed over serial. Not yet tested: joining Wi-Fi, NTP, history/rate, rules, each notifier,
  LED patterns (RGB solder bridge still open), CSV export, OTA.
- Target board: ESP32-S3 **N16R8** (16 MB flash, 8 MB octal PSRAM). **Confirmed 2026-12-16** on Mike's
  test board with esptool: ESP32-S3 (QFN56) rev v0.2, embedded 8 MB PSRAM, 16 MB quad flash (Boya),
  CH343 USB-serial on COM6, MAC xx:xx:xx:59:15:cc, so device id `5915cc` (AP `PressureMon-5915cc`).
  An N8R2 would boot-loop with the OPI PSRAM setting (README "Other boards" has the changes).
- Test board: ESP32-S3 with a **BME280** on I2C GPIO 8/9 (the same sensor as the old ESPHome unit,
  address 0x76). Also on hand: AHT20 + BMP280 combo board. BMP280-only is supported too.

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
- `esp32dev`: classic ESP32 devkit (the old ESPHome unit's board), 4 MB flash, no PSRAM, I2C on GPIO 21/22,
  `partitions_4mb.csv`. **Don't build it unless Mike asks, or as part of pushing to GitHub** (CI should build
  both envs then). It has never been compiled; expect the 1.5 MB app slot to be the tight spot.
- Per-board build flags: `I2C_SDA_PIN`, `I2C_SCL_PIN`, `BOARD_MODEL` (HA device model), `FW_ENV`
  (shown in the UI). OTA rejects an image whose header chip id doesn't match the running chip.

Build scripts follow Mike's net2rf-led repo (github.com/mikeneiderhauser/net2rf-led). Look there for
conventions and reference implementations:
- `tools/version.py`: `FW_VERSION` from `git describe` (`0.0.0-dev` without commits)
- `tools/embed_ui.py`: gzips `web/index.html` into `src/web_ui.h`. **Edit `web/index.html`, never `web_ui.h`.**
- `tools/merge_factory.py`: builds `firmware.factory.bin`
- Platform is pinned to pioarduino `55.03.38-1`, same as net2rf-led.
- `DEFAULT_NTFY_TOPIC` build flag pre-fills ntfy on new or factory-reset units
  (currently `your_long_random_topic`).
- `DEFAULT_NTFY_SYS_TOPIC` (fleet topic for system messages) is set only in the git-ignored
  `platformio_local.ini` via the `[local] build_flags` hook, so its name stays out of the repo. Mike's
  machine has one (`pressuremon_fleet_…`); CI/other machines build without it (system messages then go
  to the alert topic).

## Architecture

| File | Role |
|---|---|
| `main.cpp` | setup/loop; samples every 10 s, 1-minute averages → History → AlertEngine → MQTT state |
| `Sensors.*` | detect + read BME280 / AHT20+BMP280 / BMP280 (chip ID 0x60 vs 0x58 tells BME from BMP) |
| `History.*` | 48 h RAM ring (PSRAM; 24 h in heap without PSRAM) + per-UTC-day files `/h/<day>.bin` on LittleFS; least-squares rate |
| `AlertEngine.*` | per-rule state machine (hysteresis, cooldown, reminders, cleared messages) |
| `Notify.*` | FreeRTOS task + queue sending ntfy (JSON publish), Discord, webhook with retries (no retry on 4xx except 429). `AlertKind::System` = ntfy-only device messages (`Notify::system`), triggered from `main.cpp` `systemMessages()`: startup/update (last fw in NVS `pm/fw`), warm-up done, sensor lost/back |
| `MqttHA.*` | PubSubClient; HA discovery, retained state JSON, event entity; **main loop only** |
| `Led.*` | status LED task (WS2812 via `rgbLedWrite`, or PWM); state priority OTA > alert > sensor fault > approaching > AP > connecting > normal; reads AlertEngine's lock-free LED summary |
| `Net.*` | Wi-Fi scan runs in the main loop with cached results (`Net::requestScan`/`scanJson`); AP mode is always AP+STA so scanning doesn't switch modes. STA + fallback AP `PressureMon-<id>` with captive DNS, mDNS `pressuremon-<id>.local`, NTP |
| `WebUI.*` | ESPAsyncWebServer: `/`, `/api/*`, `/update` (OTA); basic auth user `admin`. `/api/export.csv` streams via `beginChunkedResponse` (day files by offset, then `History::ramSince` for the unflushed tail) |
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
- Short JSON keys (see `ConfigStore::toJson`). Secrets (`adminPass`, `wpass`, `ntfyToken`, `mqttPass`,
  `discUrl`): GET returns "" plus a `_has` map; POST "" keeps the saved value, "-" clears it.
- Alert rules: `cfg.rules` (max 12). Format is in README "Alert rules". Rule ids are stable keys
  for AlertEngine state; `ConfigStore::setRules` assigns missing or duplicate ids.
- Rate = least-squares slope in mbar/hr over the rule's window; needs ≥5 points and 80% window coverage.
- Level rules use sea-level pressure (`cfg.altitudeM`); rate is the same for station or sea level.
- Times are UTC epoch. Before NTP syncs, `main.cpp` keeps 1-minute records against uptime (`preSync`,
  24 h cap, 6 h without PSRAM) and backfills them with real times at sync; rate and alerts start then.
- NTP: `cfg.ntpServer` (default pool.ntp.org) + time.google.com / time.nist.gov fallbacks, applied by
  `Net::applyTimezone()` (also on settings change). "Started" waits for the clock, max 30 s after Wi-Fi.

## Open items / ideas (not started)

1. **Hardware bring-up and test** (above). Check `formatLocalTime`/TZ, the captive portal on iOS and
   Android, OTA, and the ntfy TLS (`setInsecure`) path.
2. **Multiple units on one LAN**: agreed direction is independent units, no master. Add mDNS
   advertising (`_pressuremon._tcp`) and a peers list on the dashboard. Optionally dedupe alerts:
   the lowest online device id sends a combined alert, and others suppress while it's alive.
   net2rf-led `src/peers.*` does similar mDNS + heartbeat + lowest-id election.
3. GitHub Actions workflow building both envs (`esp32s3-n16r8`, `esp32dev`) and attaching the
   `firmware.bin` / `firmware.factory.bin` of each to releases. First compile of `esp32dev` happens here
   unless Mike asks earlier.
4. Web flasher page (like net2rf-led `docs/flash/`) for flashing units from a browser.
5. Optional: Pushover destination, CA-bundle TLS verification,
   3D-printed enclosure (two chambers: board pocket + vented sensor chamber; the S3 devkit has no mounting holes).

## Notes on Mike's preferences
- Cheap BOM for a handful of units, mounted in 3D-printed enclosures.
- Wants Home Assistant integration kept, but the device must work without HA.
- Prefers features as configurable options in the web UI over separate firmware builds.
