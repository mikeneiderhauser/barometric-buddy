# CLAUDE.md: Pressure Monitor firmware

Stand-alone ESP32-S3 barometric pressure monitor. It computes the pressure rate of change on the device,
alerts through configurable rules (ntfy, Home Assistant over MQTT, Discord, generic webhook), serves a
web dashboard and settings UI, and keeps history on internal flash. It replaces a Home Assistant
automation that alerted on fast pressure changes at a friend's house. Several units will be built and
deployed at other people's houses, so remote recovery (setup portal, OTA updates) matters.

README.md is the user-facing documentation: wiring, setup, HA, rule format, API. Keep it in sync.

## Status (handoff from claude.ai chat, 2026-12-16)

- Compiles cleanly (`-Wall -Wextra`, no warnings in `src/`): ~1.38 MB flash, 16% RAM.
- **Never run on hardware.** First job: flash it, watch serial, and check sensor detection, Wi-Fi portal,
  NTP, history, rate calculation, rules and each notifier.
- The cloud build couldn't reach the PlatformIO registry, so it compiled against the **GitHub HEAD**
  of each library (vendored in `lib/`), not the versions pinned in `platformio.ini`. The first local
  `pio run` may show small API differences, most likely in ESPAsyncWebServer 3.x or ArduinoJson 7.
- Target board: ESP32-S3 **N16R8** (16 MB flash, 8 MB octal PSRAM). Mike has an S3 board plugged in
  but hasn't confirmed it's an N16R8. Check the module marking or run `pio pkg exec -- esptool.py flash_id`
  before flashing. An N8R2 boot-loops with the OPI PSRAM setting (README "Other boards" has the changes).
- Sensor on hand: AHT20 + BMP280 combo board. BME280 and BMP280-only are also supported.

## Hardware

- I2C: SDA = GPIO 8, SCL = GPIO 9, 3V3 power (`src/Shared.h`).
- Avoid GPIO 35–37 (octal PSRAM), 0/3/45/46 (strapping), 19/20 (native USB).
- GPIO 0 (BOOT) held 6 s while running = factory reset.
- Serial logs: UART ("COM") USB port at 115200 (`ARDUINO_USB_CDC_ON_BOOT=0`).

## Build / flash (Windows dev machine)

```
pio run                      # build
pio run -t upload            # flash over USB
pio device monitor           # serial logs
```
Outputs in `.pio/build/esp32s3-n16r8/`: `firmware.bin` (OTA upload via web UI) and
`firmware.factory.bin` (flash at 0x0).

Build scripts follow Mike's net2rf-led repo (github.com/mikeneiderhauser/net2rf-led). Look there for
conventions and reference implementations:
- `tools/version.py`: `FW_VERSION` from `git describe` (`0.0.0-dev` without commits)
- `tools/embed_ui.py`: gzips `web/index.html` into `src/web_ui.h`. **Edit `web/index.html`, never `web_ui.h`.**
- `tools/merge_factory.py`: builds `firmware.factory.bin`
- Platform is pinned to pioarduino `55.03.38-1`, same as net2rf-led.
- `DEFAULT_NTFY_TOPIC` build flag pre-fills ntfy on new or factory-reset units
  (currently `your_long_random_topic`).

## Architecture

| File | Role |
|---|---|
| `main.cpp` | setup/loop; samples every 10 s, 1-minute averages → History → AlertEngine → MQTT state |
| `Sensors.*` | detect + read BME280 / AHT20+BMP280 / BMP280 (chip ID 0x60 vs 0x58 tells BME from BMP) |
| `History.*` | 48 h RAM ring (PSRAM) + per-UTC-day files `/h/<day>.bin` on LittleFS; least-squares rate |
| `AlertEngine.*` | per-rule state machine (hysteresis, cooldown, reminders, cleared messages) |
| `Notify.*` | FreeRTOS task + queue sending ntfy (JSON publish), Discord, webhook with retries |
| `MqttHA.*` | PubSubClient; HA discovery, retained state JSON, event entity; **main loop only** |
| `Net.*` | STA + fallback AP `PressureMon-<id>` with captive DNS, mDNS `pressuremon-<id>.local`, NTP |
| `WebUI.*` | ESPAsyncWebServer: `/`, `/api/*`, `/update` (OTA); basic auth user `admin` |
| `Config.*` | `AppConfig` + alert rules, JSON in `/config.json` on LittleFS |
| `web/index.html` | single-page UI: dashboard (canvas charts), settings, rules editor, system |

Partitions (`partitions.csv`): 2 × 3 MB app (OTA) + ~9.9 MB LittleFS labelled `spiffs`.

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
- Times are UTC epoch; history is only recorded once NTP has synced.

## Open items / ideas (not started)

1. **Hardware bring-up and test** (above). Check `formatLocalTime`/TZ, the captive portal on iOS and
   Android, OTA, and the ntfy TLS (`setInsecure`) path.
2. **Multiple units on one LAN**: agreed direction is independent units, no master. Add mDNS
   advertising (`_pressuremon._tcp`) and a peers list on the dashboard. Optionally dedupe alerts:
   the lowest online device id sends a combined alert, and others suppress while it's alive.
   net2rf-led `src/peers.*` does similar mDNS + heartbeat + lowest-id election.
3. Web flasher page (like net2rf-led `docs/flash/`) for flashing units from a browser.
4. CSV export of history (needs a chunked response; 30 days is too big for AsyncResponseStream).
5. Optional: Pushover destination, CA-bundle TLS verification, classic ESP32 (WROOM-32E) build env,
   3D-printed enclosure (two chambers: board pocket + vented sensor chamber; the S3 devkit has no mounting holes).

## Notes on Mike's preferences
- Cheap BOM for a handful of units, mounted in 3D-printed enclosures.
- Wants Home Assistant integration kept, but the device must work without HA.
- Prefers features as configurable options in the web UI over separate firmware builds.
