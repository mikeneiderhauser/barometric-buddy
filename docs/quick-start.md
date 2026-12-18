# Barometric Buddy quick start

From parts on the table to alerts on your phone in about 15 minutes. The [README](../README.md) has
the details: every setting, alert rules, Home Assistant, the API.

## 1. What you need

- An **ESP32-S3 N16R8** dev board (16 MB flash, 8 MB PSRAM), or a classic **ESP32** devkit with 4 MB flash
- A **BME280** sensor board (or a BMP280, or an AHT20 + BMP280 combo board)
- Four wires, and a USB **data** cable (some cables only charge)
- A computer with **Chrome or Edge** for the first install
- A phone with the **ntfy** app for alerts ([Android](https://play.google.com/store/apps/details?id=io.heckel.ntfy),
  [iPhone](https://apps.apple.com/app/ntfy/id1625396347))

## 2. Wire the sensor

| Sensor | ESP32-S3 | Classic ESP32 |
|---|---|---|
| VCC / VIN | **3V3** (not 5V) | **3V3** (not 5V) |
| GND | GND | GND |
| SDA | GPIO 8 | GPIO 21 |
| SCL | GPIO 9 | GPIO 22 |

Keep the sensor away from the board's warm parts (and out of sunlight) so the temperature reading stays honest.
Pressure isn't affected.

## 3. Install the firmware

1. Plug the board into the computer. On a board with two USB-C ports, use the one marked **COM** or **UART**.
2. Open the **[browser flasher](https://mikeneiderhauser.github.io/barometric-buddy/)** in Chrome or Edge.
3. Click **Install**, pick the board's serial port, and confirm (erasing is fine for a new board).
   It picks the right firmware for the chip.
4. If it can't connect: hold **BOOT**, tap **RST**, let go of BOOT, and try again. Press **RST** once
   after the install finishes.

You only do this once. Later versions install over Wi-Fi (step 7).

## 4. Connect it to Wi-Fi

**Easiest:** when the install finishes, the flasher offers **Connect to Wi-Fi**. Pick your network, enter
its password, and it shows the device's address when it has joined; open it and bookmark it
(see the addresses in point 4 below).
(No browser? `python tools/improv.py <port> --ssid "YourNetwork"` from the repository does the same.)

**Or through its setup network:**

1. With no Wi-Fi saved, the device opens its own network: **BarometricBuddy-xxxxxx**, password
   **`barobuddy`**. Join it from your phone or computer.
2. The setup page opens by itself (if not, browse to **http://192.168.4.1**).
3. Go to **System → Wi-Fi**, tap your network, enter its password, and **Save**. The device restarts
   and joins your Wi-Fi.
4. Reconnect your phone or computer to your home Wi-Fi and open **http://barobuddy.local**.
   Later it's always at **http://barobuddy-xxxxxx.local** (the same xxxxxx as the setup network), or at
   the IP address your router shows.

Bookmark that address. If you like, set an **admin password** under System → Device so that only you can
change settings (the dashboard stays viewable).

## 5. Get alerts on your phone

1. In the ntfy app, tap **+** and subscribe to a topic with a long random name, for example
   `barobuddy_k3Jq9xR2vT8mWp4L`. Anyone who knows the name can read it, so don't use something guessable.
2. On the device: **Connections → ntfy**, turn it on, enter the same topic, and **Save**.
3. Press **Send test notification**. It should arrive on the phone within seconds.

Nothing is sent until you do this: new units have no notification destination set up. Other options
(Home Assistant, Discord, a webhook) are on the same page; see the guides in [`docs/`](./).

## 6. Wait for the first hour

The device needs about **45–60 minutes** of readings before it can work out how fast the pressure is
changing. Until then the dashboard says the rate isn't available yet. When it's ready you get a
**Monitoring active** message, and the alerts are armed.

It starts with two rules (on the **Rules** tab): **Rising fast** and **Falling fast**, at 1.5 mbar per
hour over the last 60 minutes, at **priority 5** (urgent: loud, and on Android it can break through Do Not
Disturb). You get a message when one triggers, and another when it clears.

Each rule has a **threshold** (when it fires) and a **priority** (how loudly the phone tells you, 1 silent to
5 urgent). A popular change is a quieter heads-up rule at 1 mbar/hr with priority 3, keeping priority 5 for
2 mbar/hr. Open **What the numbers mean** on the Rules tab, or see
[Choosing thresholds and priority](../README.md#choosing-thresholds-and-priority).

## 7. Day to day

- **Dashboard**: current pressure and its trend, charts from 6 hours to 30 days, and **Recent notifications**,
  which lists every message the device sent and whether it got through.
- **Status LED**: off or a dim green blink means all is well; red means an alert is active; blue means the
  setup network is on (Wi-Fi not connected). The full list is in the README.
- **Updates**: the device checks for new versions once a day and tells you (a message and a banner). Install
  with one click under **System → Firmware update**.

## Something's wrong?

| Problem | Try |
|---|---|
| `barobuddy.local` doesn't open | Use the IP address from your router's device list. Some Android phones don't support `.local` names. |
| Wrong Wi-Fi password, or the router changed | After 30 s without Wi-Fi the setup network comes back; join it and fix Wi-Fi under System. |
| No test notification | Check **Recent notifications** on the dashboard: it shows what ntfy answered. Check the topic is spelled the same in the app and on the device. |
| "Sensor problem" message or a purple blinking LED | Check the four wires, and that VCC is on 3V3. |
| Start over completely | Hold **BOOT** for 6 seconds while it's running (or System → Maintenance → Factory reset). This erases settings and history. |
