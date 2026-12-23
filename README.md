# Barometric Buddy (ESP32-S3 / ESP32)

Barometric Buddy is a stand-alone barometric pressure monitor. It measures the rate of pressure change on the device itself
and alerts when pressure rises or falls faster than a threshold (mbar/hr). No Home Assistant needed,
but it integrates with HA when one is available.

**Setting up a unit?** Start with the [quick start guide](docs/quick-start.md): wiring, installing from the
browser, Wi-Fi and phone alerts in about 15 minutes. The rest of this README is the full reference.

- Sensors: **BME280**, or the **AHT20 + BMP280** combo board, or a BMP280 alone (auto-detected)
- Rate: least-squares slope over a configurable window (default 60 min), in mbar/hr
- Alerts: a list of rules (rate in mbar/hr, or pressure level), each with its own threshold, window, cooldown, reminders, priority and destinations
- Notifications: **ntfy**, **Home Assistant** (MQTT discovery), **Discord** webhook, generic **JSON webhook**, all at once if you like (guides in [`docs/`](docs/))
- Web dashboard with charts (6 h to 30 d), settings page, Wi-Fi setup portal, OTA firmware upload
- History: 1-minute averages on internal flash (LittleFS, ~9.9 MB on the S3, default 60 days kept). No SD card. CSV export, file browser and settings backup on the System page.
- Location from nearby Wi-Fi (BeaconDB, opt-out) to fill in the altitude for sea-level pressure
- Boards: ESP32-S3 N16R8 (main target) and classic ESP32 devkits (`esp32dev`, e.g. the old ESPHome sensor).
  A unit running ESPHome can be [switched remotely](docs/migrate-from-esphome.md) from Home Assistant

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

**Update check:** once a day (System → Device → *Check for firmware updates*, on by default) the unit asks
GitHub for the latest release of this repository. When it's newer than the running firmware, the unit sends
one *Update available* system message per release and shows a banner; **Install** under System → Firmware
update downloads `barobuddy-<env>.bin` from the release and restarts. Nothing installs by itself. The
download is checked against trusted root certificates (the ESP-IDF CA bundle; building with
`-DUPDATE_PINNED_CA` uses a few pinned roots from `src/update_ca.h` instead, for a board short of flash).
On boards without PSRAM (classic ESP32) the *check* skips the certificate check: verifying GitHub's
certificate chain often doesn't fit their memory, and the check only reads a version number. The install
is always verified. A check or install that fails to connect tries again twice, 20 seconds apart. A build without a version tag
(`git describe` gives only a hash) never offers an update. Fork? Set `-DUPDATE_REPO='"owner/name"'`.

The tooling follows net2rf-led: `tools/version.py` (version from `git describe`), `tools/embed_ui.py`
(gzips `web/index.html` into `src/web_ui.h`, so edit the HTML file, not the header), `tools/merge_factory.py`.

**Releases:** GitHub Actions (`.github/workflows/build.yml`) runs the unit tests and builds both boards on
every push. Pushing a tag such as `v0.2.0` also creates a GitHub release with `barobuddy-<env>.bin` (web
update) and `barobuddy-<env>.factory.bin` (first USB flash) for each board, plus `barobuddy-<env>.bin.md5` (for ESPHome's
download-and-install, see [docs/migrate-from-esphome.md](docs/migrate-from-esphome.md)); units pick it up in their next update check. The same run publishes the
**browser flasher** (`flasher/`, [ESP Web Tools](https://esphome.github.io/esp-web-tools/)) with that
release's firmware to GitHub Pages: <https://mikeneiderhauser.github.io/barometric-buddy/>. Open it in
Chrome or Edge, plug in a board and click Install; it picks the S3 or classic ESP32 image by chip. One-time
setup: repository Settings → Pages → Source: **GitHub Actions**.


### Notifications start off
Every build ships with **no notification destination configured**: ntfy is off with no topic, and Home
Assistant, Discord and the webhook are off too. A new or factory-reset unit sends nothing until someone sets
up a destination on the Connections tab or through the API (see [Configure by API](#configure-by-api)).
There is deliberately no shared default topic: on public ntfy anyone who knows a topic can read it, and the
messages carry the device's IP address and location in the house's network.

### Setup network password
The setup network (`BarometricBuddy-xxxxxx`) uses WPA2 with the password **`barobuddy`** on new and
factory-reset units. Change it per unit under System → Wi-Fi → Setup network password (8–63 characters), or
for all units you build with `'-DDEFAULT_AP_PASS="your-password"'` in `platformio_local.ini`.

### Static IP address
By default the unit gets its address from the router (DHCP). For a fixed address, either reserve one in
the router (DHCP reservation: nothing to type on the unit) or tick **System → Wi-Fi → Static IP address**
and enter the IP address, gateway, subnet mask and DNS server (a second DNS server is optional). **Use
current address** copies what the router gave it, including the DNS server it uses now. Pick an address outside the router's DHCP range. Saving
reboots the unit. If name lookups fail with the static settings (wrong gateway, mask or DNS), the unit
switches back to DHCP until its next restart, so a typo doesn't leave it unreachable; System shows
"dhcp (static IP failed)" then. Config keys: `ipStatic`, `sIp`, `sGw`, `sMask`, `sDns1`, `sDns2`.

### Fleet topic (system messages)
To see every unit you look after come online, create one long random ntfy topic for yourself and paste it
into each unit's **Connections → ntfy → System topic** (or set `ntfySysTopic` by API). System messages
(started, updated, monitoring active, sensor problems) then go there, titled with the device name and id,
e.g. "Office (5915cc): Started", while alerts go to the household's own topic.

## First-time setup

**Wi-Fi over USB (quickest):** right after an install, the browser flasher offers **Connect to Wi-Fi**: pick
the network, enter the password, and the unit joins it and shows its address (Improv Wi-Fi over the USB
serial port). Without a browser, `tools/improv.py` does the same from a terminal (needs pyserial;
PlatformIO's Python has it):

```sh
python tools/improv.py COM6 --scan             # networks the unit can see
python tools/improv.py COM6 --ssid "Home"      # asks for the password, joins, saves
```

The unit tries the new network first and saves it only once it has joined (25 s), so a typo leaves the
old setting in place. It also works on a unit that's already set up, to move it to another network.
Then carry on at step 4. **Without USB:**

1. Power it up. With no Wi-Fi saved it opens a network **BarometricBuddy-xxxxxx** (password `barobuddy`
   unless the build or the host changed it).
2. Join it; the setup page opens (or browse to http://192.168.4.1).
3. System → Wi-Fi: tap a network from the list (or Scan again), enter the password, Save. It reboots and joins.
4. Find it at **http://barobuddy.local**. A unit that isn't set up yet also answers to that name, until
   settings are first saved from the home network (or after a factory reset). Its permanent address is
   **http://barobuddy-xxxxxx.local** (xxxxxx = the end of the setup network's name), or its IP from the
   router. If two new units are on the network at once, use the permanent addresses.
5. Optionally set an **admin password** (System → Device). The dashboard stays public; settings need user
   `admin`. Without one, anyone on the home network can change settings.
6. Set up notifications on the Connections tab (see [Notifications](#notifications)) and press **Send test
   notification**.

**Clock.** Time comes from NTP: `pool.ntp.org` by default (System → Device → NTP server; use your router's
address if the network blocks internet time servers), with time.google.com and time.nist.gov as fallbacks.
Until the clock is set (for example power is back but the internet isn't), readings are kept against
uptime (up to 24 h) and added to the history with their real times once it syncs. Rates and alerts start
at that point.

**Location and altitude.** After joining Wi-Fi (and weekly), the device sends the nearby access points'
hardware addresses to [BeaconDB](https://beacondb.net), a free open location service, and looks up the
ground elevation at that spot from Open-Meteo. While **Set altitude from location** is on, that fills in
the altitude used for sea-level pressure (and sea-level pressure rules); typing an altitude turns it off. If BeaconDB
doesn't know the nearby networks yet, it falls back to a city-level guess from the IP address, which is
shown under System but not used for the altitude. Turn the lookup off with **Look up location from Wi-Fi**
(System → Device). Rate alerts and local pressure rules don't depend on location or altitude at all.

**Pressure offset** (System → Device, also in Home Assistant): mbar added to every pressure reading, for
a sensor that reads high or low, or to make two units in the same room agree. It shifts the local and
sea-level values, the history recorded from then on and level rules; rates don't change.

If the saved Wi-Fi is unreachable for 30 s, the setup network comes back alongside so you can fix it.
Hold **BOOT** for 6 s while running to factory reset. A factory reset (button or System → Maintenance) erases
everything: settings, rules, history and the saved location.

## Alert rules

Alerts are a list of rules (up to 12), edited on the Rules tab and stored on the device in
`config.json`. Each rule has its own state, cooldown and reminders, so a 1 mbar/hr and a 2 mbar/hr rule
both fire when pressure falls 2 mbar/hr. Use the ntfy priority to make the bigger one louder.

### Choosing thresholds and priority

Two settings are easy to mix up:

- The **threshold** decides **when** a rule fires. For a rate rule it's how fast pressure is changing,
  in mbar per hour, worked out from the last `win` minutes.
- The **priority** (1–5, often written P1–P5) decides **how loudly** the message arrives. It doesn't change
  when or whether the rule fires.

What a rate means (the same bands as the dashboard's 3-hour tendency, divided by 3):

| Rate | Change over 3 h | Usually |
|---|---|---|
| under 0.5 mbar/hr | under 1.5 mbar | ordinary weather drift |
| 0.5–1.2 | 1.5–3.5 | the weather is changing |
| 1.2–2 | 3.5–6 | a quick change: a strong front, gusty wind |
| over 2 | over 6 | very rapid, usually a storm |

What the priority does on a phone with the ntfy app (its defaults):

| Priority | On the phone |
|---|---|
| 1 | silent, tucked under other notifications |
| 2 | silent |
| 3 | normal notification sound |
| 4 | long vibration, pops up over other apps |
| 5 | longer vibration, pops up; on Android it can break through Do Not Disturb once you allow ntfy to override it |

An iPhone doesn't let ntfy break through silent mode or a Focus. For an alert that must wake someone on
an iPhone, also send the rule to Home Assistant and use the companion app's critical alerts
([guide](docs/home-assistant.md#critical-alerts-on-the-phone)). Discord ignores the priority; the webhook
and the Home Assistant event carry it as `priority` for your own automations.

A good starting point is two rules per direction:

| Rule | Threshold | Priority | Effect |
|---|---|---|---|
| Falling | 1.0 mbar/hr | 3 | a normal notification: worth knowing |
| Falling fast | 2.0 mbar/hr | 5 | loud, and through Do Not Disturb where allowed |

(plus the same two for rising, if rising pressure matters to you). When pressure falls 2 mbar/hr both fire,
each with its own cooldown. The defaults on a new unit are simpler: one rule each way at 1.5 mbar/hr,
priority 5. Watch a few days of the dashboard to see what's normal for the house, then adjust. **Hold**
(minutes the condition must last) avoids alerts from a single gust or a door slamming; **Remind every**
repeats an alert that's still active.

Rule types:

- **rate**: rate of change in mbar/hr, from a best-fit line over `win` minutes (needs 80% of the window filled).
  `dir` is `rise`, `fall` or `either`. Clears when the rate drops below `clr`% of the threshold.
- **level**: sea-level pressure in mbar. `dir` is `above` or `below`. Clears once pressure is `hyst` mbar back.
- **temp**: temperature in °C (the editor shows the °F equivalent), e.g. a frost warning below 2 °C.
- **hum**: relative humidity in %, e.g. above 70 % for a damp basement. Needs a humidity sensor.

Any rule can have a **hold time** (`hold`, minutes): the condition has to last that long before the
rule alerts, like the old Home Assistant automation's "sustained for 35 minutes". While it waits, the
dashboard shows the rule as "(holding)".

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
| `type` | `rate`, `level` (sea-level pressure), `local` (pressure as the sensor reads it at this altitude), `temp` or `hum` | rate |
| `dir` | rate: `rise` / `fall` / `either`; others: `above` / `below` | fall / below |
| `thr` | mbar/hr (rate, positive), mbar, °C or % | 1.5 |
| `hold` | Condition must last this many minutes before alerting (0–720) | 0 |
| `win` | Rate window in minutes (10–360) | 60 |
| `clr` | Rate: clears below this % of `thr` | 75 |
| `hyst` | Level, temp, hum: clears this far back past `thr` (mbar, °C or %) | 1.0 |
| `cool` | Minimum minutes between alerts from this rule | 60 |
| `rep` | Remind every N minutes while still active (0 = once) | 0 |
| `nclr` | Send a "cleared" message (only if the alert was sent) | true |
| `pri` | ntfy priority 1–5 | 4 |
| `to` | Any of `ntfy`, `ha`, `discord`, `webhook` | all |
| `led` | Show this rule's alert / approaching state on the status LED | true |

A fresh unit starts with two rules: rising and falling at 1.5 mbar/hr over 60 minutes, priority 5.

### Testing rules (simulation)

System → **Rule simulation** lets you check rules end to end without waiting for the weather. Enter any of
pressure (used by sea-level and local pressure rules alike), rate (applies to every rate rule), temperature and humidity, and a duration (1–120
minutes). The rules see those values instead of the real ones; hold times, cooldowns, reminders and
"cleared" messages all work as usual, and notifications really go out, with **[SIM]** at the start of the
title (`"simulated": true` in webhook and HA event payloads). History, charts, CSV and the Home Assistant
sensor values keep the real readings; HA's alert binary sensors do follow simulated alerts. A red banner
shows while it runs. It ends by itself, on **Stop**, or at a reboot. When it ends, rules it set off send a
"[SIM] … cleared" message, and rule timers are reset at the start and the end, so a test doesn't hold back
a real alert. Same thing by API:

```sh
curl -X POST -H "X-PM: 1" -H "Content-Type: application/json" http://<ip>/api/sim \
  -d '{"rate":-2.5,"minutes":10}'
curl -X POST -H "X-PM: 1" -H "Content-Type: application/json" http://<ip>/api/sim -d '{"off":true}'
```

### Daily summary

Rules tab → Daily summary sends one quiet message a day at the hour you pick (local time): the 24-hour
pressure low and high with their times, the 3-hour trend, and the temperature and humidity range. It goes
to the ntfy alert topic at priority 2, to Discord, and to the webhook (`"event": "summary"`), when those are
set up; not to Home Assistant, which has the data already.

## Dashboard

- **Pressure** with Open-Meteo's current sea-level pressure for your location underneath (needs the
  location lookup). A steady difference usually means the altitude setting is off; a difference that
  grows over weeks points at sensor drift.
- **Rate of change** over the dashboard window, plus the **3-hour tendency** in words ("falling
  slowly", "rising quickly", using the usual barometer bands: under 0.1 mbar steady, up to 1.5 slowly,
  3.5, 6, more is very rapid).
- **Charts** for pressure, temperature (°C/°F toggle) and humidity. Hover or touch a chart to read the
  exact value and time.
- **Recent notifications**: the last 50 notifications (25 on a classic ESP32) with time, title, message
  and what each destination answered ("ntfy ok, discord HTTP 404, home assistant queued"), so you can
  check whether it alerted overnight and whether the message got through. Kept on flash across
  restarts; includes system messages even when no destination is set up. Also at `GET /api/events`.
- **Other Barometric Buddies on this network**: units find each other with a small UDP broadcast on
  port 42424 every 30 seconds and list each other's pressure, rate, temperature and active alerts, with
  a link to each one. Units are independent; there is no master. They also advertise `_barobuddy._tcp`
  over mDNS.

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

## Notifications

Each rule picks its destinations; set the destinations up on the Connections tab. Guides:

| Destination | Good for | Guide |
|---|---|---|
| **ntfy** | phone alerts with no account; system messages; self-hostable | [docs/ntfy.md](docs/ntfy.md) |
| **Home Assistant** (MQTT) | sensors and automations in HA; iPhone critical alerts via the companion app | [docs/home-assistant.md](docs/home-assistant.md) |
| **Discord** | a shared channel for family or neighbours | [docs/discord.md](docs/discord.md) |
| **Webhook** | Node-RED, n8n, scripts, anything else | [docs/webhook.md](docs/webhook.md) |

**Send test notification** (Connections tab) goes to every enabled destination with the current pressure,
temperature (°C and °F), humidity and rate. **Send urgent test** does the same at ntfy priority 5, to check
how the phone handles an urgent alert in silent mode or Do Not Disturb.

### ntfy in short

Install the ntfy app, subscribe to a long random topic, enter the same topic on the device. Alerts and
reminders use each rule's priority (1–5; 5 = max / urgent), "cleared" messages and tests use 3, the urgent
test 5. Whether 5 breaks through Do Not Disturb depends on the phone: Android can allow it, iPhone can't
(use HA's critical alerts there). Self-hosting, tokens and details: [docs/ntfy.md](docs/ntfy.md).

**System messages** (`ntfySys`, on by default once ntfy is set up) go to `ntfySysTopic` if set (see "Fleet topic"), otherwise to
the alert topic. Titles include the device id:

| Message | When | ntfy priority |
|---|---|---|
| Started / Firmware updated | after boot, once the clock is set (at most 30 s after Wi-Fi connects): version (and previous version), restart reason, sensor; IP and Wi-Fi signal only with **Hide network details** off | 2, or 4 after a crash, watchdog or brownout |
| Monitoring active | the dashboard rate (`window`) is available, so alerts are armed | 2 |
| Sensor problem | no pressure readings for 2 minutes | 4 |
| Sensor back | readings resumed | 3 |
| Update available | the daily check found a newer release (once per release) | 3 |
| Update failed | an install (from the System tab or Home Assistant) failed: the reason, version still running, free memory | 3 |

## Web API

| Method | Path | Auth | |
|---|---|---|---|
| GET | `/api/status` | no | live values, rate, alert state, device info, location |
| GET | `/api/history?hours=24` | no | bucket-averaged chart data (≤600 points, up to 31 days) |
| GET | `/api/export.csv?days=30` | no | 1-minute history as CSV (1–365 days), streamed. Columns: `epoch, time_utc, time_local, pressure_mbar, sea_level_mbar, temperature_c, temperature_f, humidity_pct` |
| GET/POST | `/api/config` | yes | settings (secrets masked; empty = keep, `-` = clear) |
| GET | `/api/scan` | yes | Wi-Fi scan (`?start=1` starts one) |
| POST | `/api/test` | yes | test notification to every destination; `?urgent=1` for the priority 5 test |
| POST | `/api/geo` | yes | look up the location now |
| POST | `/api/update/check` | yes | check GitHub for a newer release now (result in status `upd`) |
| POST | `/api/update/install` | yes | download and install the newer release, then restart; 409 if there is none |
| GET | `/api/files` | yes | files on flash (`path`, `size`), used / total bytes |
| GET | `/api/file?path=/h/20438.bin` | yes | download a file. `/config.json` is generated from the live settings and includes passwords and tokens only when an admin password is set |
| POST | `/api/file/delete?path=/h/<day>.bin` | yes | delete a history day file (only those) |
| POST | `/api/reboot`, `/api/clear-history`, `/api/factory-reset` | yes | |
| GET | `/api/events` | no | recent notifications with each destination's result (`?limit=N`) |
| GET | `/api/crash` | no | last crash / watchdog report: task, backtrace, reason (`/api/crash/dump` = raw core dump) |
| POST | `/api/crash/clear` | yes | erase the saved core dump |
| GET | `/api/partitions` | no | partition table, running app slot, and `layout`: `esphome` (switched from ESPHome: 60 KB file system, no crash reports), `barobuddy-4mb` or `other` |
| POST | `/api/events/clear` | yes | empty the notification log |
| POST | `/update` | yes | firmware upload (multipart) |
| POST | `/api/sim` | yes | rule simulation: `{"pressure","rate","temp","humidity","minutes"}` (any of the first four) or `{"off":true}` |
| GET | `/api/peers` | no | this unit and the other units heard on the network |
| GET | `/api/docs`, `/api/openapi.yaml` | no | API reference: Swagger UI (loads from unpkg.com, so the browser needs internet) over the [OpenAPI file](docs/openapi.yaml) |

"Auth" means basic auth (user `admin`) when an admin password is set; after 5 wrong passwords an
address is locked out for 30 seconds (HTTP 429). In addition, every request that
changes something (all POSTs) must carry an `X-PM: 1` header, and settings requests must be addressed to
the device's own IP, `barobuddy-<id>` name or 192.168.4.1. Browsers can't add that header to a
cross-site request, so a malicious web page opened on the home network can't reset, reconfigure or flash
the device, even with no admin password. From scripts: `curl -X POST -H "X-PM: 1" http://<ip>/api/test`.

### Configure by API

Everything on the settings pages can be set with one POST, which is handy for setting up several units.
Send only the keys you want to change (names as in `GET /api/config`):

```sh
curl -X POST http://barobuddy-xxxxxx.local/api/config \
  -H "X-PM: 1" -H "Content-Type: application/json" \
  -d '{"ntfyEn":true,"ntfyTopic":"your_long_random_topic","ntfySysTopic":"your_fleet_topic"}'
```

Add `-u admin:<password>` if an admin password is set. ntfy keys: `ntfyEn`, `ntfyServer`, `ntfyTopic`,
`ntfyToken`, `ntfySys` (system messages on/off), `ntfySysTopic`. A restored settings backup uses the same
endpoint.

**Settings backup:** System → Settings backup downloads `/config.json`; **Restore** posts it back to
`/api/config` and reboots. It also works to copy settings to another unit (the Wi-Fi settings come along).

## Tests

**Unit tests** cover the rule state machine (thresholds, hysteresis, hold time, cooldown, reminders,
"cleared" messages; `test/test_rules`), the pressure maths (sea-level pressure, rate fit, tendency words;
`test/test_calc`), the update check's version comparison (`test/test_version`) and the Improv Wi-Fi
framing (`test/test_improv`). They run on a PC with gcc, or on the board itself:

```sh
pio test -e native                                   # PC (needs gcc / MinGW)
pio test -e esp32s3-n16r8 --upload-port COM6         # on the board; flash the firmware again afterwards
```

**Device test**: `tools/device_test.py` checks a running unit over HTTP (Python 3, no packages):

```sh
python tools/device_test.py 192.168.1.50                 # read-only: endpoints, data, and that the
                                                         # request guards refuse what they should
python tools/device_test.py 192.168.1.50 --sim           # + a rule simulation (sends [SIM] notifications)
python tools/device_test.py 192.168.1.50 --auth <pass>   # + admin password and the login lockout
```

The default run changes nothing on the device. Set `BAROBUDDY_HOST` to leave out the address.

## Other boards

- **N8R2** (8 MB flash, 2 MB quad PSRAM): set `board_build.arduino.memory_type = qio_qspi`,
  `board_upload.flash_size = 8MB`, and use an 8 MB partition table (e.g. two 3 MB app slots + ~1.9 MB LittleFS).
- **Classic ESP32 (WROOM-32 / devkit)**: use the `esp32dev` environment. It assumes 4 MB flash
  (`partitions_4mb.csv`: two 1.75 MB app slots for OTA + 384 KB LittleFS, about 90 days of history; the
  oldest days are pruned when flash is 90% full) and keeps 24 h of history in RAM instead of 48 h. The
  firmware uses ~86% of an app slot. Flash a new classic unit over USB with `firmware.factory.bin`.

## Files

```
src/main.cpp         sampling, 1-minute averaging, scheduling
src/Sensors.*        BME280 / AHT20+BMP280 / BMP280 detection and reading
src/History.*        48 h RAM ring + daily files on LittleFS, rate (slope) calculation
src/AlertEngine.*    per-rule alert state machine
src/Notify.*         ntfy / Discord / webhook sender task
src/MqttHA.*         Home Assistant MQTT discovery, state and events
src/Net.*            Wi-Fi, setup AP + captive portal, mDNS, NTP
src/Improv.*         Wi-Fi setup over USB serial (Improv; framing in ImprovProto.h)
src/Geo.*            Wi-Fi geolocation (BeaconDB) and elevation (Open-Meteo)
src/FwUpdate.*       daily GitHub release check and install (Version.h compares versions)
src/Led.*            status LED patterns (own task)
src/WebUI.*          HTTP API, OTA, file browser
src/Config.*         settings (JSON on LittleFS)
web/index.html       the web UI (embedded at build time)
docs/                quick start, ntfy, Home Assistant, Discord, webhook and ESPHome-switch guides
```
