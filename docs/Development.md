# Development Notes

## Build & Flash

```sh
~/.platformio/penv/bin/pio run -e esp01_1m                       # build
~/.platformio/penv/bin/pio run -e esp01_1m -t upload -t monitor  # flash over USB + serial monitor
~/.platformio/penv/bin/pio test -e native                        # host unit tests (lib/pnmt, lib/relaycore)
tools/ota.sh [host]                                              # build (dist/esp01-relay-<version>.bin), size check, OTA upload
DEVICE_PASSWORD=secret tools/ota.sh relay-a1b2c3.local           # with web password
ENV_NAME=esp01_1m_http tools/ota.sh relay-a1b2c3.local           # variant with HTTP heartbeat
```

`web/index.html` is gzipped into `src/web/index_html.h` (PROGMEM) by `tools/embed_web.py` on every build.
Flash layout `eagle.flash.1m64.ld`: two OTA images of up to ~470 KB and 64 KB LittleFS.

## Flash budget

| Build | Image |
|---|---|
| `esp01_1m` (default) | 468.6 KB |
| `-DRELAY_NO_CLI` | −12 KB |
| `-DRELAY_NO_MDNS` | −20.6 KB |
| `esp01_1m_http` (`-DRELAY_HTTP_HEARTBEAT`) | +7 KB |

OTA needs the running and the new image side by side: the hard limit is ~481 KB, `tools/ota.sh` refuses images above
470 KB (`SIZE_LIMIT`). Static RAM is 37.8 KB; string literals live in RAM on the ESP8266, so log format strings use
`LOGF` (PSTR) and constant texts `F()`.

## Hardware

| Item | GPIO | Notes |
|---|---|---|
| Relay 1 (GPIO driver) | 0 | ESP-01S relay v1.0, active low |
| Relay 2 (GPIO driver) | 2 | DIY boards; LED must be disabled or on GPIO1 |
| LC-Tech relays 1-4 | 1 (TX) | `A0 <ch> <0/1> <A0+ch+state>`, 9600 / 115200 baud, TX only |
| Status LED | 2 (or 1 on the old ESP-01) | active low |
| Button (optional) | 3 (RX), 0 or 2 | to GND, internal pull-up |

UART use: full (log + CLI) by default; log only when the button is on GPIO3; off with the LC-Tech driver or the LED on TX.
Pins, driver, relay count, polarity and baud rate are applied at boot: saving them restarts the device (the relay
states are carried over in RTC memory, so there is no click).

## Execution Model

Everything runs in `loop()`; there are no tasks. Each step must stay well below the ESP8266 software watchdog (~3 s):

| Module | Work |
|---|---|
| `net/wifi_manager` | STA connect, setup AP, station pause while an AP client is connected |
| `net/web_portal` | `ESP8266WebServer`, captive DNS |
| `net/mqtt_service` | PubSubClient; DNS 1 s, TCP 2 s timeout, reconnect back-off 5-60 s, 4-message inbound ring |
| `net/pnmt_client` | PNMT state machine, EVENT queue (4 active), DNS with 1 s timeout every 30 s |
| `app/relay` | `relaycore::RelayLogic` per channel (pulse, auto-off, max-on, failsafe), persistence |
| `app/health` | WiFi loss / health reboot policy, heap fragmentation guard, LED system state, HTTP heartbeat (optional, blocking up to ~4 s) |

## Persistent data

| Where | What |
|---|---|
| `/config.json`, `/config.bak.json` | Configuration (factory reset removes them) |
| `/pnmt.cnt` | PNMT frame counter reservation (+64 blocks) |
| `/relay.st` | Relay bit mask, only with `powerOn = last` (written 5 s after the last change) |
| `/boot.cnt` | Quick power-cycle counter (setup AP after 4) |
| RTC user memory, blocks 0-3 | Relay states + hardware, restart reason marker |
| RTC user memory, blocks 4-55 | PNMT executed-command table (8 entries) |

RTC blocks 64-95 belong to the OTA bootloader and are not used.

## Source Layout

| Path | Purpose |
|---|---|
| `src/app/app.*` | Setup/loop, serial use, MQTT topics, telemetry, HA discovery (one message per loop pass), mDNS, restart/BOOT reason |
| `src/app/config.*` | Config model (char arrays), JSON, validation, LittleFS with backup, small state files |
| `src/app/relay.*` | Relay controller for 1-4 channels |
| `src/app/reporter.*` | MQTT state/event and PNMT EVENT on changes |
| `src/app/commands.*` | Command dispatcher shared by MQTT, PNMT and CLI |
| `src/app/button.*`, `health.*`, `cli.*`, `rtc_state.*`, `log.*` | Button, health, serial CLI, RTC memory, logging |
| `src/hw/relay_driver.*`, `led.*` | GPIO / LC-Tech output, status LED |
| `src/net/` | WiFi, MQTT, PNMT client, web portal |
| `lib/pnmt/` | PNMT-UDP codec + SHA-1/HMAC (platform-independent) |
| `lib/relaycore/` | Relay state machine, argument parsing, templates, back-off (platform-independent) |
| `web/index.html` | Web interface |

## REST API

| Method | Path | Purpose |
|---|---|---|
| GET | `/api/status` | Device, relays, WiFi, MQTT, PNMT (incl. pending events), heartbeat, LED |
| GET / PUT | `/api/config` | Read (secrets masked as `********`) / validate, save, apply. 400 `{error, field}`; `{ok, restart: true}` for board changes |
| GET | `/api/relay` | `{relays: [{relay, name, state, source, ago, offIn, pulse, switches, onSeconds, failsafe}]}` |
| POST | `/api/relay?relay=<n>&state=on\|off\|toggle`, `?relay=<n>&pulse=<s>` | Switch (`relay` default 1, `src=web` marks the UI) |
| GET | `/api/wifi/scan?start=1`, then `/api/wifi/scan` | Asynchronous scan: `{running: true}` until `{networks: [...]}` |
| POST | `/api/identify`, `/api/setup-ap` | Blink LED 10 s / open the setup AP for 5 min |
| POST | `/api/pnmt?action=heartbeat\|reset-counter` | PNMT heartbeat now / restart frame counter at 1 |
| POST | `/api/ota` | Firmware update (multipart field `firmware`) |
| POST | `/api/reboot`, `/api/factory-reset` | Device actions |

Optional HTTP basic auth (user `admin`) when a web password is configured.

## Serial CLI

115200 baud, line based with echo (only when the UART is fully free). `help` lists the commands:
`version`, `status`, `relay [n] on|off|toggle`, `pulse [n] [s]`, `wifi scan`, `wifi <ssid> [password]`, `get [key]`,
`set <key> <value>` (dotted keys as in `/api/config`, e.g. `set relay.count 2`, `set relay.channels[1].name Pump`),
`config export|import`, `pnmt heartbeat|reset-counter|events`, `cmd <path> [arg]`, `identify`, `setup-ap`, `reboot`,
`factory-reset yes`.

## PNMT

PNMTD node: HMAC-SHA1 key (32 hex chars), suite HMAC-SHA1/64 (or NONE), session mode without JOIN, ACK mode
"on request". EVENT channel of relay n = `pnmt.eventChannel + n - 1`, codes `codeOn` / `codeOff`. A newer change
replaces an undelivered EVENT of the same relay. Unanswered EVENTs are retried after `eventRetryBaseSeconds` × 2ⁿ
(±10 %), capped at `eventRetryMaxSeconds`, until `eventRetryMinutes`; they are kept in RAM only.
