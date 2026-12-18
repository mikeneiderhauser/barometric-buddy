# Switching a unit from ESPHome to Barometric Buddy

A classic ESP32 (or ESP32-S3) that runs ESPHome can be switched to Barometric Buddy without touching it:
ESPHome downloads the firmware itself, and hands over its Wi-Fi and the MQTT login so the unit comes back
on the same network and shows up in Home Assistant. All of it is done from Home Assistant (ESPHome
Builder and the device page), so remote access to HA is enough.

If you can plug the unit into a computer instead, the [browser flasher](https://mikeneiderhauser.github.io/barometric-buddy/)
is simpler and gives the full flash layout (see [Limits](#limits)).

## What you need

- ESPHome on the unit with the **Arduino** framework (`esp32: framework: type: arduino`), ESPHome 2024.6
  or later (the list form of `ota:`). With the ESP-IDF framework the unit has no room for Barometric
  Buddy's settings: use USB instead.
- **MQTT in Home Assistant**: the Mosquitto broker add-on and the MQTT integration. Barometric Buddy
  reports to HA over MQTT, not through the ESPHome connection.
- A login for the broker: a Home Assistant user works (Settings → People → Users).
- The sensor on the pins Barometric Buddy uses: classic ESP32 SDA = GPIO 21, SCL = GPIO 22
  (ESP32-S3: 8 / 9). BME280, BMP280 or AHT20 + BMP280.

## 1. Add the switch-over to the ESPHome config

In ESPHome Builder, add the `mqtt_user` and `mqtt_password` secrets (Secrets, top right), then add these
parts to the device's config. Keep everything else; if `ota:` is a single entry, turn it into the list
shown here.

```yaml
esphome:
  # ... name etc. as before
  includes:
    - <nvs.h>

substitutions:
  bb_ssid: !secret wifi_ssid             # the same Wi-Fi the ESPHome device uses
  bb_pass: !secret wifi_password
  bb_mqtt_host: "192.168.1.10"           # Home Assistant's IP (Settings -> System -> Network)
  bb_mqtt_user: !secret mqtt_user
  bb_mqtt_pass: !secret mqtt_password

http_request:
  verify_ssl: false
  buffer_size_rx: 4096   # GitHub's download redirect has a very long address
  buffer_size_tx: 2048
  timeout: 30s

ota:
  - platform: esphome
    password: !secret ota_password       # your existing OTA settings
  - platform: http_request

button:
  - platform: template
    name: "Switch to Barometric Buddy"
    icon: mdi:swap-horizontal
    on_press:
      - lambda: |-
          nvs_handle_t h;
          if (nvs_open("bbseed", NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_str(h, "ssid", "${bb_ssid}");
            nvs_set_str(h, "pass", "${bb_pass}");
            nvs_set_str(h, "mqtt_host", "${bb_mqtt_host}");
            nvs_set_str(h, "mqtt_user", "${bb_mqtt_user}");
            nvs_set_str(h, "mqtt_pass", "${bb_mqtt_pass}");
            nvs_commit(h);
            nvs_close(h);
          }
      - ota.http_request.flash:
          url: https://github.com/mikeneiderhauser/barometric-buddy/releases/latest/download/barobuddy-esp32dev.bin
          md5_url: https://github.com/mikeneiderhauser/barometric-buddy/releases/latest/download/barobuddy-esp32dev.bin.md5
```

For an ESP32-S3 (16 MB flash, 8 MB PSRAM) use `barobuddy-esp32s3-n16r8.bin` in both URLs. The release must
be v0.1.3 or later. A `"` or `\` in a password breaks the C string in the button: give the button its own
secret with those characters escaped (`\"`, `\\`) instead of reusing `wifi_password`.

Install it as usual (Install → Wirelessly). The unit still runs ESPHome; the button shows up on its
device page in Home Assistant.

## 2. Press the button

Settings → Devices & services → ESPHome → the device → **Switch to Barometric Buddy**. The unit saves the
settings, downloads the firmware (about 1.6 MB), checks it against the `.md5` file and restarts. The
ESPHome device then goes unavailable.

At first start Barometric Buddy takes the Wi-Fi and MQTT settings (only on a unit with no Wi-Fi saved),
erases the handed-over copy, joins the network and turns its Home Assistant connection on. Within a
minute or two a **Barometric Buddy** device appears under Settings → Devices & services → MQTT. Its
**Visit** link opens the unit's web page (from the home network).

## 3. Afterwards

- Set the rest up on the unit's web page or over MQTT: altitude (it can find it by itself), rules,
  notifications. See the [quick start](quick-start.md) from step 5 and the [Home Assistant guide](home-assistant.md).
- Move dashboards and automations from the old ESPHome entities, then delete the ESPHome device in HA.
- The router usually gives it the same IP (same MAC), but the name changes to `barobuddy-xxxxxx`.

## If the switch doesn't start

Watch the device's **Logs** in ESPHome Builder while pressing the button. `HTTP_CLIENT: Out of buffer`
with "Failed to connect to MD5 URL" means the `buffer_size_rx` / `buffer_size_tx` lines above are missing:
GitHub answers with a redirect to an address of about a thousand characters, more than the default
512-byte buffers hold. The unit then simply stays on ESPHome.

## If it doesn't come back

ESPHome's bootloader stays on the chip and has OTA rollback on: the new firmware runs on trial and
confirms itself once it has been on Wi-Fi for a minute. If it never gets online (wrong Wi-Fi password,
for example), **power it off and on**: the bootloader goes back to ESPHome. Without Wi-Fi it also opens
its setup network **BarometricBuddy-xxxxxx** (password `barobuddy`), where someone on site can enter the
Wi-Fi by hand.

## Limits

An update can't change the flash layout, so the unit keeps ESPHome's: the same 1.75 MB firmware slots
(updates keep working) but only 60 KB for Barometric Buddy's settings and history, enough for about ten
days of history files (the chart of the last day or two and the alerts are unaffected). A USB install with the browser
flasher later sets up the full layout; it erases the unit, so settings have to be entered again.
