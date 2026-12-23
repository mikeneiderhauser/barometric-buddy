# Home Assistant

The device works without Home Assistant, but if you have it, it can show up there as a device with
sensors and an alert event. Two ways to connect; use either or both.

| | MQTT (recommended) | REST |
|---|---|---|
| Needs | an MQTT broker | nothing extra |
| Set up | automatic (discovery) | YAML |
| Alerts arrive | instantly, as an event | by polling |
| Works when HA restarts | yes (retained state, re-announces) | yes |

## MQTT

### 1. A broker

If you don't have one, install the **Mosquitto broker** add-on (Settings → Add-ons → Add-on store), start
it, and add the **MQTT** integration (Settings → Devices & services). Create a Home Assistant user for the
device (Settings → People → Users, e.g. `barobuddy`); the add-on accepts HA users as MQTT logins.

### 2. The device

**Connections → Home Assistant (MQTT)**: turn it on and fill in

| Field | Value |
|---|---|
| Host | your HA address, e.g. `192.168.1.10` or `homeassistant.local` |
| Port | `1883` |
| User / password | the HA user from step 1 |
| Base topic | leave the default `barobuddy/<id>` unless you have a reason |
| Discovery prefix | `homeassistant` (HA's default) |

Save. The System tab's status table shows "connected to ..." within a few seconds. If the broker can't be
reached, the device retries with a growing delay (15 s up to 5 min) so the rest of it stays responsive.

### 3. What appears in HA

A device named after the unit (Settings → Devices & services → MQTT) with:

| Entity | Type | Notes |
|---|---|---|
| Pressure | sensor, mbar | station pressure |
| Sea-level pressure | sensor, mbar | uses the altitude setting |
| Temperature | sensor, °C | HA converts to °F if your system uses it |
| Humidity | sensor, % | empty with a BMP280-only board |
| Pressure rate | sensor, mbar/h | over the dashboard window |
| Active alerts | sensor | names of active rules, or `none` |
| Alert / Rising alert / Falling alert | binary sensors | on while a rule is active |
| Pressure alert | event | fires on every alert (see below) |
| Firmware | update | installed and latest version (from the daily update check, System → Device on the unit); shows under Settings → Updates, and **Install** there installs the GitHub release like the unit's own button |
| Update check | diagnostic sensor | the update check's last result, e.g. `up to date`, or why GitHub couldn't be reached: DNS lookup failed, a TLS error, or no connection, with the largest free memory block (0.1.8 or later) |
| Altitude, Altitude from location, Pressure offset, Restart, Check for updates | config entities | see [Settings from Home Assistant](#settings-from-home-assistant) |
| *rule* (on/off), *rule* threshold / priority / window | config entities | one set per alert rule, named after it |
| IP address, MAC address, Wi-Fi signal | diagnostic sensors | under Diagnostic on the device page; the MAC also links the device to router integrations |

The pressure sensors are sent without HA's "pressure" device class on purpose. With it, HA would show
them in its unit system's unit (inHg in a US install), and MQTT discovery has no way to suggest mbar.
Statistics and history graphs work the same. Entities added by firmware before this change keep the unit
HA picked then: open the entity's settings and set the unit to mbar, or delete the device in HA and
let it be rediscovered.

State is published once a minute as one retained JSON message, so HA has values right after it restarts.
The device publishes `online`/`offline` (last will) for availability.

#### Settings from Home Assistant

With **Allow changes from Home Assistant** on (Connections → Home Assistant, on by default), the device
page has a **Configuration** section: the altitude, whether the location lookup may set it, the pressure
offset (mbar added to the sensor's reading, 0.1.8 or later), a Restart button, a **Check for updates** button
(runs the update check now; its result shows in the Update check sensor), and for each alert rule a switch (on/off), its threshold, priority (1–5) and, for rate rules, its
window in minutes. Changes are saved on the unit at once, with the same limits as its web page, and show up
there too. Setting the altitude turns "Altitude from location" off, so the lookup doesn't overwrite it.
New, renamed or deleted rules (made on the unit's web page) get their entities added or removed.

Anyone who can publish to your broker can change these (and install firmware updates), so keep the broker
behind a login; turn the option off to make the unit read-only from HA.

Topics: settings state `<base>/settings` (retained JSON), commands `<base>/set/alt`, `<base>/set/altAuto`
(`ON`/`OFF`), `<base>/set/rule/<id>/on|thr|pri|win`, and `<base>/cmd` with `restart` or `install`.

#### Dashboard

[`dashboards/barometric-buddy.yaml`](dashboards/barometric-buddy.yaml) is a ready-made dashboard view
(built-in cards only): current values and a rate gauge, 48-hour and 30-day history, the alert log, and
the settings above. Paste it into a dashboard's raw configuration editor under `views:`, once per unit,
and replace `barometric_buddy` with each unit's entity prefix (instructions at the top of the file).
HA blueprints can't create dashboards, so this is a copy-and-replace template.

### 4. Alert automations

The device doesn't put notifications on your phone through HA by itself: it fires the **Pressure alert**
event, and an HA automation turns that into a phone notification. Until you add one, alerts and the
**Send test notification** button only show up in the event entity's history (the device's status line
says `home assistant queued` once it's published).

The event fires for every rule that has **Home Assistant** ticked in its destinations, and for the test
button. Event types: `rising`, `falling` (rate rules), `above`, `below` (pressure level, temperature, humidity
rules), `cleared`, `test`, and `system` for device messages (started / firmware updated, warm-up done,
sensor lost / back, update available / failed). System events are sent whenever MQTT is on, independent of the ntfy system-message
setting. Each event carries `rule`, `rule_type`, `value`, `threshold`, `priority`
(1–5), `pressure`, `temperature`, `humidity`, `simulated` (true for the rule simulation, whose titles
start with `[SIM]`), `title` and `message`.

#### Easiest: the blueprint

[`docs/blueprints/barobuddy-notify.yaml`](blueprints/barobuddy-notify.yaml) sends alerts, tests,
"cleared" and system messages to phones with the Home Assistant app and/or as Home Assistant
notifications (the bell in the sidebar). Each rule keeps one notification, so a new alert or its
"cleared" message replaces the last one. Options: **Phones** (any number of companion-app phones), **Notify action** (optional, e.g. a notify
group such as `notify.phone_and_watch`; comma-separated for several),
**Critical alerts on phones** (priority-5 rules sound in silent mode and Do Not Disturb: iPhone Critical
Alert, Android alarm stream; other alerts are time-sensitive / high priority), **Also show in Home
Assistant**, and which message kinds to include. The phone's notify action is taken from its device name
(`notify.mobile_app_<name>`); if a phone was renamed after the app registered and gets nothing, check
the action's name under Developer tools → Actions and use the hand-written automation below. Import it from Settings →
Automations & scenes → Blueprints → Import blueprint with
`https://github.com/mikeneiderhauser/barometric-buddy/blob/main/docs/blueprints/barobuddy-notify.yaml`
(or copy it to `/config/blueprints/automation/barobuddy/barobuddy-notify.yaml` on the HA machine and
reload automations), then **Create automation** from it, pick the unit's Pressure alert entity, save, and press the device's
**Send test notification**. An automation made from the older version keeps working after you
re-import (Blueprints → ⋮ → Re-import); edit it to add phones.

#### Or by hand

```yaml
alias: Pressure alert to phone
triggers:
  - trigger: state
    entity_id: event.barometric_buddy_pressure_alert
conditions:
  - condition: template
    value_template: >
      {{ trigger.from_state is not none and trigger.from_state.state not in ['unavailable','unknown']
         and trigger.to_state.attributes.event_type in ['rising','falling','above','below','test'] }}
actions:
  - action: notify.mobile_app_your_phone
    data:
      title: "{{ trigger.to_state.attributes.title }}"
      message: "{{ trigger.to_state.attributes.message }}"
```

Check the entity id under Settings → Entities; it follows the device name (`Barometric Buddy` →
`event.barometric_buddy_pressure_alert`).

### Critical alerts on the phone

Unlike ntfy, the Home Assistant companion app can send **iPhone Critical Alerts**, which sound even in
silent mode and Do Not Disturb, and alarm-stream notifications on Android:

```yaml
actions:
  - action: notify.mobile_app_your_iphone
    data:
      title: "{{ trigger.to_state.attributes.title }}"
      message: "{{ trigger.to_state.attributes.message }}"
      data:
        push:
          sound:
            name: default
            critical: 1
            volume: 1.0
  - action: notify.mobile_app_your_android
    data:
      title: "{{ trigger.to_state.attributes.title }}"
      message: "{{ trigger.to_state.attributes.message }}"
      data:
        ttl: 0
        priority: high
        channel: alarm_stream
```

To send critical alerts only for one rule, add a condition on `trigger.to_state.attributes.rule`.

### Notification log

Every event the device fires is stored in HA's history, but the logbook (and the **Activity** panel on
the device page) only says "Pressure alert detected an event"; the title and message sit in the event's
attributes. This automation writes each one to the logbook as readable text:

```yaml
alias: Barometric Buddy notification log
mode: queued
triggers:
  - trigger: state
    entity_id: event.barometric_buddy_pressure_alert
conditions:
  - condition: template
    value_template: >
      {{ trigger.from_state is not none and trigger.from_state.state not in ['unavailable','unknown']
         and trigger.to_state.state not in ['unavailable','unknown'] }}
actions:
  - action: logbook.log
    data:
      name: "{{ trigger.to_state.attributes.title }}"
      message: "{{ trigger.to_state.attributes.message | replace('\n', ' ') }}"
      entity_id: event.barometric_buddy_pressure_alert
```

The entries then show in the Logbook, in the device page's Activity panel, and on any dashboard with a
**Logbook card** (Edit dashboard → Add card → Logbook, or in YAML):

```yaml
type: logbook
title: Barometric Buddy notifications
target:
  entity_id: event.barometric_buddy_pressure_alert
hours_to_show: 168
```

(Older HA versions use `entities: [event.barometric_buddy_pressure_alert]` instead of `target`.) HA keeps
history for 10 days by default (`recorder:` `purge_keep_days`). With several units, list each unit's
event entity in the trigger and the card.

The device keeps its own list too: **Recent notifications** on its dashboard shows the last 50 with what
each destination answered (ntfy, Discord, webhook, HA), also without HA, and `GET /api/events` returns
it as JSON (a REST sensor could read it).

### Other ideas

- Graph pressure and rate on a dashboard with the history or statistics graph card.
- Use the **Falling alert** binary sensor to close awnings or flash a light.
- Run your own rules in HA from the **Pressure rate** sensor, and keep the device's rules as the backup
  that works when HA is down.

### Topics

Units first set up before the Barometric Buddy rename used `pressuremon/<id>` topics and
`pressuremon_<id>` ids. Current firmware removes those retained discovery entries when it connects and
announces the device again under the new ids, so HA shows it as a new device (named after the unit):
update any automations that used the old entity ids.

| Topic | Contents |
|---|---|
| `barobuddy/<id>/state` | retained JSON: `pressure`, `sea_level`, `temperature`, `humidity`, `rate`, `active`, `rising`, `falling` |
| `barobuddy/<id>/event` | alert events (JSON, as above) |
| `barobuddy/<id>/status` | `online` / `offline` |
| `homeassistant/.../barobuddy_<id>/.../config` | discovery (retained) |

## REST (no broker)

`/api/status` needs no login, so HA can poll it:

```yaml
rest:
  - resource: http://barobuddy-xxxxxx.local/api/status
    scan_interval: 60
    sensor:
      - name: "Pressure"
        value_template: "{{ value_json.pressure }}"
        unit_of_measurement: "mbar"
        device_class: pressure
      - name: "Pressure rate"
        value_template: "{{ value_json.rate }}"
        unit_of_measurement: "mbar/h"
      - name: "Outdoor temperature"
        value_template: "{{ value_json.temp }}"
        unit_of_measurement: "°C"
        device_class: temperature
      - name: "Active pressure alerts"
        value_template: "{{ value_json.active }}"
```

Use the IP address instead of the `.local` name if HA can't resolve mDNS. With REST, alerts are only seen
when HA polls, so build automations on the `Active pressure alerts` sensor, or use MQTT for instant events.
