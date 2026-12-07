# ESP-01 Relay

Wi-Fi relay firmware for the **ESP-01S** (ESP8266, 1 MB flash) with **1 to 4 relays**. Switch the relays from the
built-in web interface, the REST API, **MQTT** (with Home Assistant discovery), **PNMT-UDP** commands, the serial CLI
or an optional button. Every change can be reported over MQTT and as a PNMT EVENT.

## Supported boards

| Board | Driver | Relays | Settings (Relays tab) |
|---|---|---|---|
| ESP-01S Relay v1.0, [espRelay-ESP01S](https://github.com/VorosEgyes/espRelay-ESP01S) | GPIO | 1 | GPIO0, active low (default) |
| [LC-Tech](https://www.fambach.net/esp01-relay-platinen/) 1-relay (STC15F104) | LC-Tech serial | 1 | baud 9600 or 115200 |
| LC-Tech 2-relay (STM8 / N76E003) | LC-Tech serial | 2 | baud 115200 (some 9600) |
| LC-Tech 4-relay | LC-Tech serial | 4 | baud 9600 or 115200 |
| DIY: relays on GPIO0 and GPIO2 | GPIO | 2 | LED off or on GPIO1 |

LC-Tech boards are driven over the UART (`A0 <relay> <0|1> <checksum>`); their mode switch must be in the mode where
the ESP-01 controls the MCU. With this driver the serial log and CLI are off. Only 1 MB modules (ESP-01S, black PCB)
are supported; check with `esptool.py flash_id`.

GPIO0 and GPIO2 must be high at boot. Boards that switch the relay on with GPIO0 high click briefly during boot; the
ESP-01S relay v1.0 (active low) does not.

## Setup

1. Flash once over USB (ESP-01 programmer, GPIO0 to GND while powering up):
   `~/.platformio/penv/bin/pio run -e esp01_1m -t upload`
2. Without WiFi the device opens the access point **`ESP01-Relay-<id>`**, password **`King2025`**. Connect and open
   `http://192.168.4.1/`.
3. **Relays** tab: choose the board (driver, number of relays, baud rate), names, power-on state, timers.
   **Network** tab: WiFi, MQTT, PNMT. Board changes restart the device.
4. Afterwards the interface is reachable at `http://relay-<id>.local/` (set a web password under System).

The setup AP opens again when WiFi is not connected for 3 minutes, after **4 quick power cycles** (each within
10 s of power-on), by holding the button for 10 s, or from the System tab / `cmd/setup-ap`.

Over USB serial (115200 baud, GPIO driver only): `wifi MyNetwork secret`, `status`, `relay 2 on`; `help` lists all commands.

## Relay functions

Per relay: on / off / toggle, **pulse** (on for N seconds), auto-off after N seconds, maximum on-time, power-on state
(off, on, last). For all relays: failsafe state when MQTT and PNMT are unreachable for N minutes.
Software restarts (OTA, reboot command, watchdog) keep the relay states without a click.

## Integrations

- **HTTP:** `POST /api/relay?relay=2&state=on|off|toggle`, `POST /api/relay?relay=1&pulse=5`, `GET /api/relay`.
- **MQTT:** `<base>/relay/<n>/set` (`ON`, `OFF`, `TOGGLE`), `<base>/relay/<n>/pulse` (seconds),
  `<base>/relay/<n>/state` (retained), `<base>/relay/<n>/event`, `<base>/status`, `<base>/telemetry`,
  commands on `<base>/cmd/<path>` with results on `<base>/result`. Home Assistant discovery adds one switch and one
  pulse button per relay plus reboot / identify buttons and diagnostic sensors.
- **PNMT-UDP:** BOOT, HEARTBEAT, EVENT on every change (channel = relay, codes for on / off, retried with back-off),
  commands `cmd/relay[/n] on|off|toggle`, `cmd/pulse[/n] [s]`, `cmd/identify`, `cmd/setup-ap`, `cmd/reboot`,
  `get/state`, `get/info`, `ping`. Protocol: [docs/PNMT-UDP.md](docs/PNMT-UDP.md).

Each report (MQTT state, MQTT event, PNMT EVENT) can be switched on and off and limited to sources
(web, api, mqtt, pnmt, button, cli, boot, timer, failsafe).

## LED (GPIO2)

| Pattern | Meaning |
|---|---|
| Mirrors relay 1 | Ready (or off, configurable) |
| Blinking 2 Hz | Not connected to WiFi |
| Double blink | Setup AP open |
| Short flash every 2 s | A health channel (MQTT, PNMT, HTTP heartbeat) fails |
| Fast blink | Identify |

Updates: web interface (System) or `tools/ota.sh <host>`. Development notes: [docs/Development.md](docs/Development.md),
design: [docs/Plan.md](docs/Plan.md).
