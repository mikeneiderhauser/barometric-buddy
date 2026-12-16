# Generic webhook

For anything that isn't built in (Node-RED, n8n, Zapier, IFTTT, a Home Assistant webhook trigger, your
own script), the device can POST each alert as JSON to a URL you choose. It gets alerts, reminders,
"cleared" messages, tests and the daily summary (if turned on), not system messages.

## Set up

1. **Connections → Webhook**: turn it on, enter the URL (`http://` or `https://`), Save.
2. Press **Send test notification**: your endpoint should receive an `"event": "test"` request.
3. In each rule that should use it, tick **Webhook** under destinations (Rules tab).

## Request

`POST <your URL>` with `Content-Type: application/json`:

```json
{
  "device": "Office",
  "id": "5915cc",
  "event": "falling",
  "rule": "Falling fast",
  "rule_type": "rate",
  "value": -1.42,
  "threshold": 1.0,
  "pressure": 1003.2,
  "temperature_c": 21.6,
  "humidity_pct": 35.4,
  "priority": 4,
  "reminder": false,
  "window_min": 60,
  "time": 1797424800,
  "title": "Office: Falling fast",
  "message": "Falling -1.42 mbar/hr (alert at -1.00 over 60 min).\nNow 1003.2 mbar."
}
```

| Field | Meaning |
|---|---|
| `device`, `id` | device name and its 6-character id (from the MAC address) |
| `event` | `rising`, `falling` (rate rules), `above`, `below` (level, temp, hum rules), `cleared`, `test`, `summary` (daily summary; the text is in `message`) |
| `simulated` | true when caused by the rule simulation (title starts with `[SIM]`) |
| `rule`, `rule_type` | rule name; `rate`, `level` (pressure), `temp` or `hum` |
| `value` | rate rules: rate in mbar/hr (negative = falling). Level rules: sea-level pressure in mbar |
| `threshold` | the rule's threshold (mbar/hr for rate rules, mbar for level rules) |
| `pressure` | current station pressure, mbar |
| `temperature_c`, `humidity_pct` | current readings; `null` if not available (no humidity on a BMP280) |
| `priority` | the rule's priority (1–5), for mapping onto other services |
| `reminder` | `true` for a repeat while the rule stays active |
| `window_min` | rate window in minutes |
| `time` | Unix time (UTC seconds) |
| `title`, `message` | ready-made text, the same as ntfy and Discord get |

Unavailable numbers are sent as `null`. Respond with any 2xx status. Other responses are retried 3 times
(5, 10, 15 s apart), except 4xx errors other than 429, which aren't retried. The last result is shown
under Connections → Notifications.

## Security

- The device sends no authentication header. To keep strangers out of your endpoint, use a long random
  path or a query token in the URL, e.g. `https://example.com/hooks/pressure?key=k3Jq9xR2vT8m`. The URL
  is stored like the other settings (not masked).
- For `https://` URLs the device doesn't verify the certificate, so self-signed certificates work.

## Examples

**Home Assistant webhook trigger** (an alternative to MQTT with no broker). URL:
`http://homeassistant.local:8123/api/webhook/pressure-k3Jq9xR2vT8m`

```yaml
triggers:
  - trigger: webhook
    webhook_id: pressure-k3Jq9xR2vT8m
    allowed_methods: [POST]
    local_only: true
actions:
  - action: notify.mobile_app_your_phone
    data:
      title: "{{ trigger.json.title }}"
      message: "{{ trigger.json.message }}"
```

**Node-RED:** an *http in* node (POST, `/pressure`) → your flow → an *http response* node (status 200).
The payload arrives parsed in `msg.payload`.

**Quick test from a PC:**

```sh
python -c "import http.server as h,json
class H(h.BaseHTTPRequestHandler):
  def do_POST(s):
    print(json.loads(s.rfile.read(int(s.headers['Content-Length']))));s.send_response(200);s.end_headers()
h.HTTPServer(('',8099),H).serve_forever()"
```

Then set the webhook URL to `http://<your PC's IP>:8099/` and press **Send test notification**.
