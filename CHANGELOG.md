# Changelog

The release workflow copies the section for each tag into its GitHub release. Add a section here before
tagging (`## vX.Y.Z`, newest first).

## v0.1.14

- Fixed a memory leak: every weather comparison (each 30 minutes) and update check lost some memory. After
  about a day, secure connections started to fail: updates (also from Home Assistant), ntfy and the weather
  comparison. A unit that already refuses to update needs a restart first, then the update.

## v0.1.13

- **Update links go to the Firmware update card:** the dashboard banner and the ntfy *Update available*
  notification open the System tab at *Firmware update* (also `http://<unit>/#update`).

## v0.1.12

- **Update check on classic ESP32 boards (no PSRAM):** the check no longer verifies GitHub's certificate.
  Verifying it needs more memory than these boards often have free, so checks failed at random ("X509 - A
  fatal error occurred"). The check only reads the latest version number; the install still verifies the
  certificate, so a spoofed server can't install anything.
- **Retries:** an update check or install that can't connect, or is short of memory, tries again twice,
  20 seconds apart.

## v0.1.11

- **Home Assistant:** the *Update check* sensor follows the unit again on units that ran 0.1.8. HA kept
  that sensor's old template, so it stayed on the first status it saw.

## v0.1.10

Classic ESP32 boards (no PSRAM) ran out of heap for HTTPS: the update check failed ("SSL - Memory
allocation failed") and units could restart around a check.

- **Less memory on boards without PSRAM:** the RAM history keeps 400 minutes instead of 24 hours (enough
  for 6-hour rule windows; charts and the daily summary read older minutes from flash), and the
  weather-model comparison runs every 3 hours instead of every 30 minutes.
- **One HTTPS connection at a time** (update check, location and weather lookups, ntfy, Discord, webhook).
- **Update check skips GitHub when memory is too short** and says so, instead of risking a crash.
- **`GET /api/partitions`:** partition table, running app slot and layout (`esphome` for units switched
  from ESPHome, `barobuddy-4mb`, or `other`).
- System tab shows the largest free memory block.

## v0.1.9

- **Fix:** Home Assistant's *Firmware* entity stopped updating on 0.1.8 (HA rejected the extra `status`
  field). The update check's result now has its own MQTT topic.
- "Could not start" in the update status reports the largest free memory block.

## v0.1.8

- **Local pressure rules:** new rule type *local* on pressure as the sensor reads it at the unit's height
  (not corrected to sea level), in the web UI, Home Assistant and the rule simulator.
- **Pressure offset** (System → Device, and in Home Assistant): mbar added to every reading, to make two
  units agree.
- **Update diagnostics:** a failed GitHub connection now says which step failed (DNS lookup, TLS error with
  its reason, or no connection) and how much memory was free. Failed or refused installs send *Update
  failed* / *Update not started* system messages.
- **Home Assistant:** *Check for updates* button and *Update check* sensor.
- **History on small file systems:** when the file system fills up (60 KB on units switched from
  ESPHome) the oldest day files are removed straight away, so readings keep being saved.
- Dashboard template shows local pressure first and adds the new entities.

## v0.1.7

- **Fix:** watchdog reset when an MQTT send stalled during Home Assistant discovery.
- **Crash reports over Wi-Fi:** `/api/crash`, `/api/crash/dump`, `/api/crash/clear`, and a *Last crash*
  card on the System tab. Releases include `.elf` debug symbols to decode them.
- Blueprint: send alerts to phones with the Home Assistant app, or to a notify action (e.g. a group of
  phone + watch).

## v0.1.6

- **Fix:** the update check failed on classic ESP32 boards (the release JSON was too big for the heap). It
  now reads the latest tag from GitHub's redirect.

## v0.1.5

- **Settings from Home Assistant:** altitude, altitude from location, restart, and each alert rule's
  on/off, threshold, priority and window (option *Allow changes from Home Assistant*).
- Home Assistant dashboard template (`docs/dashboards/barometric-buddy.yaml`).

## v0.1.4

- Home Assistant: IP address, MAC address and Wi-Fi signal sensors, and a *Firmware* update entity with
  Install.

## v0.1.3

- Wi-Fi setup over USB (Improv), from the browser flasher or `tools/improv.py`.
- Remote switch from ESPHome (`docs/migrate-from-esphome.md`).

## v0.1.2

- Static IP option for Wi-Fi.

## v0.1.1

- Quick start guide; thresholds and alert priority explained in the UI.
- **Fix:** update install, release parsing and a boot crash in DNS/SNTP.

## v0.1.0

- First release: on-device rate of change, alert rules (rate, level, temperature, humidity), ntfy, Home
  Assistant (MQTT), Discord and webhook notifications, web dashboard and settings, history on flash, setup
  portal, daily update check with one-click install, browser flasher.
