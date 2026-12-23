# ntfy

[ntfy](https://ntfy.sh) is the simplest way to get alerts on a phone: a free app, no account, and the
device sends straight to it. It's the default destination, and the only one that also gets the device's
**system messages** (started, updated, sensor problems).

## Quick start (public ntfy.sh server)

1. Install the ntfy app ([Android](https://play.google.com/store/apps/details?id=io.heckel.ntfy),
   [F-Droid](https://f-droid.org/packages/io.heckel.ntfy/), [iPhone](https://apps.apple.com/app/ntfy/id1625396347)).
   A browser also works: https://ntfy.sh/app.
2. In the app, tap **+** and subscribe to a topic. Use a long, random name such as
   `pressure_k3Jq9xR2vT8mWp4L`. On the public server anyone who knows a topic can read and post to it,
   so the name is effectively the password.
3. On the device: **Connections → ntfy**, turn it on, keep the server `https://ntfy.sh`, enter the same
   topic, and Save.
4. Press **Send test notification**. It arrives within a few seconds with the current pressure,
   temperature (°C and °F), humidity and rate.
5. Press **Send urgent test** with the phone on silent or Do Not Disturb, to see how a priority 5 alert
   behaves (see [Priority and Do Not Disturb](#priority-and-do-not-disturb)).

ntfy starts **off with no topic** on every new or factory-reset unit; nothing is sent until you do the steps
above (or set `ntfyEn` and `ntfyTopic` through the API, see the README's "Configure by API"). There's no
shared default topic on purpose: a public topic is readable by anyone who knows it, and messages include
the device's local IP address.

## What gets sent

| Kind | Title | Priority | Tag |
|---|---|---|---|
| Alert | `<device>: <rule name>` | the rule's priority (1–5) | 📈 / 📉 (rate), ⬆️ / ⬇️ (level) |
| Reminder (rule still active) | `<device>: <rule name> (still active)` | the rule's priority | as above |
| Cleared | `<device>: <rule name> cleared` | 3 | ✅ |
| Test | `<device>: test notification` | 3 | 🧪 |
| Urgent test | `<device>: urgent test notification` | 5 | 🚨 |
| System message | `<device> (<id>): Started` etc. | 2–4 | varies |

Tapping a notification opens the device's dashboard (when the phone is on the same network).
**Hide network details** (Connections → ntfy, on by default) keeps the device's IP address and Wi-Fi signal
out of the messages; the tap link then uses `http://barobuddy-xxxxxx.local/` instead of the IP. A rule only
goes to ntfy if **ntfy** is ticked in its destinations.

The device uses ntfy's [JSON publish API](https://docs.ntfy.sh/publish/#publish-as-json): a POST to the
server root with `topic`, `title`, `message`, `priority`, `tags` and `click`. Failed sends are retried 3
times (5, 10, 15 s apart); 4xx errors such as a wrong topic or token aren't retried, except 429 (rate
limited). The result of the last send is shown under Connections → Notifications.

## Priority and Do Not Disturb

| Priority | ntfy name | Phone behaviour (defaults) |
|---|---|---|
| 1 | min | no sound or vibration, hidden under other notifications |
| 2 | low | no sound or vibration |
| 3 | default | normal sound and vibration |
| 4 | high | long vibration burst, pop-over notification |
| 5 | max / urgent | very long vibration bursts, pop-over notification |

ntfy has no separate "critical" flag; whether priority 5 gets through Do Not Disturb depends on the phone:

- **Android:** in the system settings, allow the ntfy app (or just its *max priority* notification
  channel) to override Do Not Disturb. Then priority 5 rings even when the phone is silenced.
- **iPhone:** true Critical Alerts need an Apple entitlement that the ntfy app doesn't have, so priority 5
  won't break through silent mode or a Focus. Allowing ntfy in the Focus settings helps for Focus modes.
  If an alert must wake someone on an iPhone, send that rule to Home Assistant as well and use the
  companion app's critical notifications (see [Home Assistant](home-assistant.md#critical-alerts-on-the-phone)).

A common setup: a 1 mbar/hr rule at priority 3 and a 2 mbar/hr rule at priority 5. The README's
[Choosing thresholds and priority](../README.md#choosing-thresholds-and-priority) explains the numbers.

## System messages and the fleet topic

System messages (`Started`, `Firmware updated`, `Monitoring active`, `Sensor problem`, `Sensor back`, `Update available`, `Update failed`) go to
the **System topic** if one is set, otherwise to the alert topic. Turn them off with **System messages**
under Connections → ntfy. Titles carry the device id, so one topic can collect them from every unit you
look after: subscribe to it on your own phone, and the people living with the units only get the alerts.
Paste the same System topic into each unit (or set `ntfySysTopic` through the API).

## Access tokens

If the topic is protected (on ntfy.sh with an account and reserved topics, or on your own server), create
an access token and paste it into **Access token**. The device sends it as `Authorization: Bearer <token>`.
The field shows as empty after saving; leave it empty to keep the saved token, or enter `-` to remove it.

## Self-hosting ntfy

Run your own ntfy server if you'd rather not rely on the public one, want topics nobody else can read, or
want alerts to keep working on the local network when the internet is down (the phone then has to be on
the same network too).

### Run the server

ntfy is a single binary or Docker image. A minimal Docker Compose file:

```yaml
services:
  ntfy:
    image: binwiederhier/ntfy
    command: serve
    restart: unless-stopped
    environment:
      NTFY_BASE_URL: https://ntfy.example.com
      NTFY_CACHE_FILE: /var/cache/ntfy/cache.db
      NTFY_AUTH_FILE: /var/lib/ntfy/user.db
      NTFY_AUTH_DEFAULT_ACCESS: deny-all       # nothing is readable without a login
      NTFY_BEHIND_PROXY: "true"
      NTFY_UPSTREAM_BASE_URL: https://ntfy.sh   # instant delivery to iPhones (see below)
    volumes:
      - ./cache:/var/cache/ntfy
      - ./lib:/var/lib/ntfy
    ports:
      - "8080:80"
```

Put it behind your usual reverse proxy (Caddy, Nginx Proxy Manager, Traefik, Cloudflare Tunnel) for HTTPS.
The [ntfy install docs](https://docs.ntfy.sh/install/) cover other ways to run it, and there's a
community Home Assistant add-on if HA already runs on your network.

### Users, access and a token for the device

```sh
docker compose exec ntfy ntfy user add --role=admin you          # for your phone
docker compose exec ntfy ntfy user add barobuddy                 # for the devices
docker compose exec ntfy ntfy access barobuddy 'pressure_*' write-only
docker compose exec ntfy ntfy token add barobuddy                 # prints tk_...
```

On the device, set **Server** to `https://ntfy.example.com` (no topic in the URL), the topic, and the
`tk_...` token as **Access token**. In the phone app, add the server under Settings → Manage users with your
own login, then subscribe to the topic on that server.

### Things to know

- **iPhones** get instant notifications only through Apple's push service, which self-hosted servers
  reach via ntfy.sh: set `upstream-base-url: https://ntfy.sh` (as above). Only a hash of the topic and a
  "poll now" request pass through ntfy.sh; the message itself stays on your server. Android doesn't need
  this.
- **HTTPS and certificates:** the device doesn't verify the server's certificate (so self-signed and
  internal certificates work), but phones do. Use a real certificate, for example from Let's Encrypt via
  the reverse proxy.
- **Plain HTTP on the LAN** works too: set the server to `http://192.168.1.10:8080`. The token then
  travels unencrypted on your network, and phones only get alerts while on that network.
- **Several houses:** units at other houses need to reach your server over the internet, so expose it
  through the reverse proxy or a tunnel and give each house its own topic. Grant the device user
  `write-only` access so a leaked token can't read anything.
