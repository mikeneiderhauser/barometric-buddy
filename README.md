# Pressure Monitor (ESP32-S3 / ESP32)

Stand-alone barometric pressure monitor. It measures the rate of pressure change on the device itself
and alerts when pressure rises or falls faster than a threshold (mbar/hr). No Home Assistant needed,
but it integrates with HA when one is available.

- Sensors: **BME280**, or the **AHT20 + BMP280** combo board, or a BMP280 alone (auto-detected)
- Rate: least-squares slope over a configurable window (default 60 min), in mbar/hr
- Alerts: a list of rules (rate in mbar/hr, or pressure level), each with its own threshold, window, cooldown, reminders, priority and destinations
- Notifications: **ntfy**, **Home Assistant** (MQTT discovery), **Discord** webhook, generic **JSON webhook**, all at once if you like
- Web dashboard with charts (6 h to 30 d), settings page, Wi-Fi setup portal, OTA firmware upload
- History: 1-minute averages on internal flash (LittleFS, ~9.9 MB on the S3, default 60 days kept). No SD card. CSV export from the System page.
- Boards: ESP32-S3 N16R8 (main target) and classic ESP32 devkits (`esp32dev`, e.g. the old ESPHome sensor)

## Hardware

| Sensor pin | ESP32-S3 (`esp32s3-n16r8`) | Classic ESP32 (`esp32dev`) |
|---|---|---|
| VCC | 3V3 (not 5V) | 3V3 (not 5V) |
| GND | GND | GND |
| SDA | GPIO 8 | GPIO 21 |
| SCL | GPIO 9 | GPIO 22 |

Power the sensor from 3V3: some breakouts pull SDA/SCL up to their supply, and ESP32 pins are not 5 V tolerant.
Pins are set per board in `platformio.ini` (`I2C_SDA_PIN` / `I2C_SCL_PIN`).
On the S3, avoid GPIO 35–37 (octal PSRAM), 0/3/45/46 (strapping) and 19/20 (USB).
On the classic ESP32, avoid GPIO 6–11 (flash), 0/2/5/12/15 (strapping) and 34–39 (input only).

The build targets an **N16R8** module (16 MB flash, 8 MB octal PSRAM). For an N8R2 board, see
"Other boards" below.

## Build and flash

```
pio run -t upload          # S3 (the default target), first time over USB
pio device monitor         # logs at 115200 on the UART ("COM") port

pio run -e esp32dev -t upload   # classic ESP32 (not built by plain `pio run`)
```

The build also writes `.pio/build/<env>/firmware.factory.bin` (bootloader + partitions + app),
which you can flash at 0x0 with any ESP flashing tool, e.g. `esptool.py write_flash 0x0 firmware.factory.bin`.
After that, update over the web: System → Firmware update → `firmware.bin` from the same `<env>`
folder. The device refuses an image built for the other chip.

The tooling follows net2rf-led: `tools/version.py` (version from `git describe`), `tools/embed_ui.py`
(gzips `web/index.html` into `src/web_ui.h`, so edit the HTML file, not the header), `tools/merge_factory.py`.

### ntfy default topic
`platformio.ini` sets `DEFAULT_NTFY_TOPIC="your_long_random_topic"`, so every freshly flashed or
factory-reset unit starts with ntfy on and that topic set. Remove that line to ship units with ntfy off.

### Fleet topic (system messages)
To see every unit you build come online, set a fleet topic in `platformio_local.ini` (git-ignored, so the
name stays out of the repo):

```ini
[local]
build_flags =
    '-DDEFAULT_NTFY_SYS_TOPIC="your_long_random_fleet_topic"'
```

New and factory-reset units then send their system messages (started, updated, monitoring active, sensor
problems) there, titled with the device name and id, e.g. "Office (5915cc): Started". The host can change
or clear it under Connections → ntfy → System topic, or turn system messages off. Units that already have
saved settings keep their current system topic until changed or factory reset.

## First-time setup

1. Power it up. With no Wi-Fi saved it opens a network **PressureMon-xxxxxx** (open, setup only).
2. Join it; the setup page opens (or browse to http://192.168.4.1).
3. System → Wi-Fi: tap a network from the list (or Scan again), enter the password, Save. It reboots and joins.
4. Find it at **http://pressuremon-xxxxxx.local** or its IP (shown on the router or in the serial log).
5. Set an **admin password** (System → Device). The dashboard stays public; settings need user `admin`.
6. System → **Send test notification**.

**Clock.** Time comes from NTP: `pool.ntp.org` by default (System → Device → NTP server; use your router's
address if the network blocks internet time servers), with time.google.com and time.nist.gov as fallbacks.
Until the clock is set (for example power is back but the internet isn't), readings are kept against
uptime (up to 24 h) and added to the history with their real times once it syncs. Rates and alerts start
at that point.

If the saved Wi-Fi is unreachable for 30 s, the setup network comes back alongside so you can fix it.
Hold **BOOT** for 6 s while running to factory reset.

## Alert rules

Alerts are a list of rules (up to 12), edited on the Rules tab and stored on the device in
`config.json`. Each rule has its own state, cooldown and reminders, so a 1 mbar/hr and a 2 mbar/hr rule
both fire when pressure falls 2 mbar/hr. Use the ntfy priority to make the bigger one louder.

Two rule types:

- **rate**: rate of change in mbar/hr, from a best-fit line over `win` minutes (needs 80% of the window filled).
  `dir` is `rise`, `fall` or `either`. Clears when the rate drops below `clr`% of the threshold.
- **level**: sea-level pressure in mbar. `dir` is `above` or `below`. Clears once pressure is `hyst` mbar back.

Stored format (also what `GET/POST /api/config` uses under `"rules"`):

```json
"rules": [
  {"id":1, "en":true, "name":"Falling 1 mbar/hr", "type":"rate", "dir":"fall", "thr":1.0, "win":60,
   "clr":75, "cool":60, "rep":0, "nclr":true, "pri":3, "to":["ntfy","ha"]},
  {"id":2, "en":true, "name":"Falling 2 mbar/hr", "type":"rate", "dir":"fall", "thr":2.0, "win":60,
   "clr":75, "cool":60, "rep":30, "nclr":true, "pri":5, "to":["ntfy","ha","discord"]},
  {"id":3, "en":true, "name":"Below 990", "type":"level", "dir":"below", "thr":990, "hyst":1.0,
   "cool":180, "rep":0, "nclr":true, "pri":4, "to":["ntfy"]}
]
```

| Key | Meaning | Default |
|---|---|---|
| `id` | Stable id (assigned automatically) | |
| `en` | Enabled | true |
| `name` | Shown in notifications (max 31 chars) | |
| `type` | `rate` or `level` | rate |
| `dir` | rate: `rise` / `fall` / `either`; level: `above` / `below` | fall / below |
| `thr` | mbar/hr (rate) or mbar (level), always positive | 1.5 |
| `win` | Rate window in minutes (10–360) | 60 |
| `clr` | Rate: clears below this % of `thr` | 75 |
| `hyst` | Level: clears this many mbar back past `thr` | 1.0 |
| `cool` | Minimum minutes between alerts from this rule | 60 |
| `rep` | Remind every N minutes while still active (0 = once) | 0 |
| `nclr` | Send a "cleared" message (only if the alert was sent) | true |
| `pri` | ntfy priority 1–5 | 4 |
| `to` | Any of `ntfy`, `ha`, `discord`, `webhook` | all |
| `led` | Show this rule's alert / approaching state on the status LED | true |

A fresh unit starts with two rules: rising and falling at 1.5 mbar/hr over 60 minutes.

## Status LED

The onboard LED shows device state and, optionally, alerts (System → Status LED). S3 boards use the
WS2812 RGB LED on **GPIO 48**; on YD-ESP32-S3 style boards it's only connected once the **"RGB" solder
pads** are bridged. Classic ESP32 devkits use the plain LED on GPIO 2 (same patterns, no colours).

| Priority | Pattern | Meaning |
|---|---|---|
| 1 | white, fast flicker | firmware update in progress |
| 2 | red, slow pulse | alert active: falling / below |
| 2 | red, double blink | alert active: rising / above |
| 3 | purple, 1 blink/s | sensor not responding |
| 4 | amber, slow pulse | approaching an alert |
| 5 | blue, 1 s on / 1 s off | setup network (AP) on |
| 6 | cyan, short blink | connecting to Wi-Fi / waiting for the clock |
| 7 | off, or a dim green blink every 5 s | normal (`ledBeat`) |

Settings (`/api/config` keys): `ledMode` 0 off / 1 status only / 2 status + alerts (default 2),
`ledBri` brightness % (20), `ledBeat` heartbeat (false), `ledNear` "approaching" at this % of a rate rule's
threshold, 0 = off (75; level rules count as approaching within their `hyst`), `ledQs` / `ledQe` quiet hours
in local time (equal = none), `ledQa` still show alerts in quiet hours (true), `ledPin` (-1 = none) and
`ledRgb`. Changing the pin or type reboots. Alert and approaching states update once a minute with the rules.

## Home Assistant

Two options; use either or both.

**MQTT (recommended).** Needs a broker (e.g. the Mosquitto add-on). Enable MQTT in Settings and the device
appears under Settings → Devices with these entities: Pressure, Sea-level pressure, Temperature, Humidity,
Pressure rate (mbar/h), Active alerts (rule names), Alert, Rising alert, Falling alert, and an **event**
entity, *Pressure alert*, with event types `rising`, `falling`, `above`, `below`, `cleared`, `test`. Each
event carries `rule`, `value`, `threshold`, `title` and `message`. A rule only reaches HA if `ha` is in its `to` list.

Example automation:

```yaml
alias: Pressure alert to phone
triggers:
  - trigger: state
    entity_id: event.pressure_monitor_pressure_alert
conditions:
  - condition: template
    value_template: "{{ trigger.to_state.attributes.event_type in ['rising','falling','above','below'] }}"
actions:
  - action: notify.mobile_app_your_phone
    data:
      title: "{{ trigger.to_state.attributes.title }}"
      message: "{{ trigger.to_state.attributes.message }}"
```

Topics: `pressuremon/<id>/state` (retained JSON), `pressuremon/<id>/event`, `pressuremon/<id>/status` (online/offline).

**REST (no broker).** `/api/status` needs no login:

```yaml
rest:
  - resource: http://pressuremon-xxxxxx.local/api/status
    scan_interval: 60
    sensor:
      - name: "Pressure"
        value_template: "{{ value_json.pressure }}"
        unit_of_measurement: "mbar"
        device_class: pressure
      - name: "Pressure rate"
        value_template: "{{ value_json.rate }}"
        unit_of_measurement: "mbar/h"
      - name: "Active pressure alerts"
        value_template: "{{ value_json.active }}"
```

## ntfy

Install the ntfy app and subscribe to the topic. On the public server, anyone who knows the topic can read
it, so keep it long and random. Messages are sent with ntfy's JSON publish API; alerts and reminders use
each rule's priority (`pri`), tests and "cleared" messages use the default priority (3). Tapping a
notification opens the device dashboard (when the phone is on the same network).

**Priority.** ntfy's highest level is **5 (max / urgent)**: long vibration bursts and a pop-over
notification. Use it for the rule that must wake someone. ntfy has no separate "critical" flag; whether 5
gets through Do Not Disturb depends on the phone. On Android you can let the ntfy app (or its max-priority
notification channel) override Do Not Disturb in the system notification settings. On iPhone, true
Critical Alerts need an Apple entitlement that ntfy doesn't advertise, so don't rely on 5 breaking
through Do Not Disturb or silent mode there. A Pushover destination (open item) is the option if that matters.

**System messages** (`ntfySys`, on by default) go to `ntfySysTopic` if set (see "Fleet topic"), otherwise to
the alert topic. Titles include the device id:

| Message | When | ntfy priority |
|---|---|---|
| Started / Firmware updated | after boot, once the clock is set (at most 30 s after Wi-Fi connects): version (and previous version), restart reason, IP, RSSI, sensor | 2, or 4 after a crash, watchdog or brownout |
| Monitoring active | the dashboard rate (`window`) is available, so alerts are armed | 2 |
| Sensor problem | no pressure readings for 2 minutes | 4 |
| Sensor back | readings resumed | 3 |

Failed sends are retried 3 times (5, 10, 15 s apart), except 4xx errors such as a bad topic or token.

## Web API

| Method | Path | Auth | |
|---|---|---|---|
| GET | `/api/status` | no | live values, rate, alert state, device info |
| GET | `/api/history?hours=24` | no | bucket-averaged chart data (≤600 points) |
| GET | `/api/export.csv?days=30` | no | 1-minute history as CSV (1–365 days), streamed; also System → Export history |
| GET/POST | `/api/config` | yes | settings (secrets masked; empty = keep, `-` = clear) |
| GET | `/api/scan` | yes | Wi-Fi scan |
| POST | `/api/test` | yes | test notification to every destination |
| POST | `/api/reboot`, `/api/clear-history`, `/api/factory-reset` | yes | |
| POST | `/update` | yes | firmware upload (multipart) |

## Other boards

- **N8R2** (8 MB flash, 2 MB quad PSRAM): set `board_build.arduino.memory_type = qio_qspi`,
  `board_upload.flash_size = 8MB`, and use an 8 MB partition table (e.g. two 3 MB app slots + ~1.9 MB LittleFS).
- **Classic ESP32 (WROOM-32 / devkit)**: use the `esp32dev` environment. It assumes 4 MB flash
  (`partitions_4mb.csv`: two 1.5 MB app slots + 896 KB LittleFS, roughly 5 weeks of history; the oldest
  days are pruned when flash is 90% full) and keeps 24 h of history in RAM instead of 48 h.

## Files

```
src/main.cpp         sampling, 1-minute averaging, scheduling
src/Sensors.*        BME280 / AHT20+BMP280 / BMP280 detection and reading
src/History.*        48 h RAM ring + daily files on LittleFS, rate (slope) calculation
src/AlertEngine.*    per-rule alert state machine
src/Notify.*         ntfy / Discord / webhook sender task
src/MqttHA.*         Home Assistant MQTT discovery, state and events
src/Net.*            Wi-Fi, setup AP + captive portal, mDNS, NTP
src/Led.*            status LED patterns (own task)
src/WebUI.*          HTTP API, OTA
src/Config.*         settings (JSON on LittleFS)
web/index.html       the web UI (embedded at build time)
```
