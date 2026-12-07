# ESP-01 Relay — v1.0 Plan

Wi-Fi relay on an **ESP-01S** (ESP8266, 1 MB flash) that switches **1 to 4 relays** (ESP-01S relay v1.0 with one
relay on GPIO0, LC-Tech serial boards with 1, 2 or 4 relays, DIY boards with relays on GPIO0 and GPIO2). Firmware layout, web interface,
config handling and protocols are taken from `~/source/twobutton32` (called **the reference** below) and cut down to
fit the ESP8266: about 50 KB free heap, about 470 KB maximum image size with OTA, no FreeRTOS tasks.

The relay can be switched and read over **the web UI / REST API**, **MQTT** (with Home Assistant discovery),
**PNMT-UDP** commands and, optionally, a local button. Every state change is reported over MQTT and as a PNMT EVENT.

**Status (2026-12-08):** implemented; firmware builds (468.6 KB image, see §10), 79 native tests pass. Not yet tested on
hardware (§13). Changes against the first version of this plan: multi-relay support (§2.1, §4.1, §5, §6), file names
`/pnmt.cnt` and `/relay.st`, LED polarity configurable, the "test without saving" button in the Relay tab was dropped.

## 1. Goals and Non-Goals

Goals:

- Same source layout, config model (JSON, validation, masked secrets), web UI style, REST API, OTA, serial CLI,
  restart/BOOT reasons and health/reboot policy as the reference
- Relay control: `on`, `off`, `toggle`, `pulse <s>` (on for N seconds, then off), auto-off timer, power-on state,
  inverted output, maximum on-time as a safety limit
- Protocols: MQTT (state, set, telemetry, commands, HA discovery as a `switch`), PNMT-UDP v1 (BOOT, HEARTBEAT,
  COMMAND/CMD_RESULT, EVENT on state change), HTTP REST
- Setup AP without buttons (the ESP-01 usually has none): automatically without WiFi, and by power cycling
- OTA from the first version on, image ≤ 470 KB (measured, see §10)

Non-goals (dropped from the reference because of flash/RAM):

| Reference feature | Why dropped | Replacement |
|---|---|---|
| Generic action lists (MQTT / PNMT / HTTP / Pushover per trigger) | Code size, RAM for job queue and press records | Fixed reporting of state changes (§5) |
| Pushover / any HTTPS (`WiFiClientSecure`, BearSSL) | ~60–100 KB flash, ~20 KB heap for a TLS session | None |
| Outgoing HTTP actions | `HTTPClient` + action engine | Optional build flag for the HTTP heartbeat only (§7) |
| FreeRTOS tasks (MQTT task, action worker, LED task, task watchdog) | ESP8266 has no FreeRTOS | Cooperative, non-blocking `loop()` |
| WS2812 LED patterns, per-trigger LED reactions | One plain status LED | 5 fixed LED patterns (§4.3) |
| Two buttons, single/double/long per button, service combos | ESP-01 has 2 usable GPIOs | Optional single button (§4.2), power-cycle setup AP |
| Last 10 press records with per-action results | RAM | Last switch source + time, counters |

Old **512 KB** ESP-01 modules (blue PCB) are not supported: the image does not fit twice for OTA.
Check the flash size with `esptool.py flash_id` (needs `Detected flash size: 1MB`) or replace the flash chip.

## 2. Hardware

### 2.1 Board and relay modules

| Item | Pin | Notes |
|---|---|---|
| Relay (GPIO driver) | **GPIO0** (default), relay 2 on **GPIO2** | "ESP-01S Relay v1.0" / espRelay-ESP01S: transistor on GPIO0, active low (ESPHome `inverted: true`). DIY boards: a second relay on GPIO2. Polarity configurable (`activeLow`, default `true`) |
| Relay (LC-Tech driver) | UART TX (GPIO1), **115200** or 9600 baud | LC-Tech 1/2/4-relay boards with an STC/STM8/N76E003 MCU: `A0 <ch> <0/1> <A0+ch+state>`, e.g. relay 2 on `A0 02 01 A3`. The baud rate depends on the board. Disables the serial log and CLI |
| Status LED | **GPIO2**, active low | Blue LED on the ESP-01S. On the old ESP-01 the LED sits on TX (GPIO1). Must be disabled or moved when relay 2 uses GPIO2 |
| Optional button | **GPIO3 (RX)** to GND, internal pull-up | Disabled by default (RX is needed for the CLI and flashing) |

Driver types: `gpio` (1–2 relays, default) and `lctech` (1–4 relays). Both are built in and chosen in the config
(`relay.driver`, `relay.count`). Supported boards (sources: github.com/VorosEgyes/espRelay-ESP01S,
fambach.net/esp01-relay-platinen):

| Board | Driver | Relays | Settings |
|---|---|---|---|
| ESP-01S Relay v1.0, espRelay-ESP01S | `gpio` | 1 | GPIO0, active low |
| LC-Tech 1-relay (STC15F104) | `lctech` | 1 | 9600 or 115200 baud |
| LC-Tech 2-relay (STM8 / N76E003) | `lctech` | 2 | 115200 (some 9600) |
| LC-Tech 4-relay (optocouplers) | `lctech` | 4 | 9600 or 115200 |
| DIY: relays on GPIO0 + GPIO2 | `gpio` | 2 | LED off or on GPIO1 |

LC-Tech boards have a mode switch (S1); the ESP must drive the MCU over the UART ("mode 1" on most boards). Some
newer LC-Tech revisions expect an AT handshake from the ESP before they accept frames; that is not implemented
(open point, §14). The driver repeats all frames 2 s after boot and every 60 s.

### 2.2 Boot pin constraints

- GPIO0 and GPIO2 must be **high at boot**, otherwise the ESP8266 enters the flash mode. Modules that drive the relay
  with GPIO0 low = on are safe; a module with GPIO0 high = on clicks during boot. Documented in the README.
- GPIO2 toggles during the ROM boot log (UART1 TX); a relay on GPIO2 may click briefly at power-on. GPIO0 is the default.
- The relay output is set to its power-on state **as the first thing in `setup()`**, before WiFi and config load (with
  the polarity from a small RTC/flash shadow, §4.1), so the time in an undefined state is as short as possible.

## 3. Architecture

```mermaid
flowchart LR
    Web[Web UI + REST API] --> Cmd[Command dispatcher]
    MQTTin[MQTT set / cmd] --> Cmd
    PNMTin[PNMT COMMAND] --> Cmd
    Btn[Optional button] --> Cmd
    CLI[Serial CLI] --> Cmd
    Cmd --> Relay[Relay controller<br/>timers, safety limits]
    Relay --> Drv[Driver gpio / lctech]
    Relay -- state change --> Report[Reporter]
    Report --> MQTTout[MQTT state retained]
    Report --> PNMTev[PNMT EVENT queue<br/>retry with back-off]
    Health[Health + watchdog] --> LED[Status LED]
    Core[Config JSON on LittleFS] --- Cmd
```

### Execution model

Everything runs in `loop()` as non-blocking state machines, each step well below the ESP8266 software watchdog (~3 s):

| Module | Work per `loop()` |
|---|---|
| `wifi_manager` | STA connect / reconnect, setup AP, captive DNS |
| `web_portal` | `ESP8266WebServer::handleClient()` |
| `mqtt_service` | `PubSubClient::loop()`, reconnect with back-off; connect timeout 2 s (`setSocketTimeout`), outgoing messages from a small ring buffer |
| `pnmt_client` | UDP state machine (as the reference, it is already non-blocking), EVENT retry queue |
| `relay` | Pulse / auto-off / max-on timers, deferred persistence of the state |
| `button`, `led`, `health`, `cli` | Polling |

Blocking calls are limited: DNS lookups use `WiFi.hostByName()` with 1 s timeout (no `pnmt-dns` task), the optional
HTTP heartbeat uses `HTTPClient` with 2 s timeout. No `delay()` in `loop()` except `delay(1)` / `yield()` at the end.

## 4. Relay, Button, LED

### 4.1 Relay controller (`src/app/relay.*`)

Board settings (`relay.*`, a change restarts the device):

| Setting | Default | Meaning |
|---|---|---|
| `driver` | `gpio` | `gpio` or `lctech` |
| `count` | 1 | Number of relays: 1–2 (`gpio`), 1–4 (`lctech`) |
| `activeLow` | `true` | Output level for "on" (`gpio`) |
| `baud` | 115200 | UART speed (`lctech`): 9600 or 115200 |
| `failsafe` | `none` | `none`, `off`, `on`: state of all relays when no control channel (MQTT, PNMT) answered for `failsafeMinutes` |
| `failsafeMinutes` | 10 | |

Per relay (`relay.channels[n]`, always 4 entries, the first `count` are used):

| Setting | Default | Meaning |
|---|---|---|
| `name` | `Relay <n>` | Display name, HA entity name, `{name}` |
| `pin` | 0 / 2 | GPIO for `gpio` (0 or 2, each relay its own) |
| `powerOn` | `off` | State after power-on: `off`, `on`, `last` |
| `autoOffSeconds` | 0 | Every `on` turns off again after N s (0 = never) |
| `pulseSeconds` | 1 | Default duration for `pulse` without argument |
| `maxOnMinutes` | 0 | Safety limit: forced off after N min on, regardless of source (0 = off) |

- Operations: `set(on, source)`, `toggle(source)`, `pulse(seconds, source)`. `source` is one of
  `web`, `api`, `mqtt`, `pnmt`, `button`, `cli`, `boot`, `timer`, `failsafe` and is reported with the change.
- A running pulse is ended by any explicit `on`/`off`. `pulse` while on: stays on and turns off after N s.
- `last`: the states (bit mask) are kept in **RTC user memory** (survives soft resets and crashes) and written to
  flash (`/relay.st`) 5 s after the last change, only when a relay uses `powerOn = last`.
- Counters since boot: switches, on-time in seconds; last change (state, source, seconds ago).

### 4.2 Optional button (`src/app/button.*`)

- Off by default. When enabled (`button.enabled`, pin GPIO3, the serial CLI then only sends, it no longer reads):
  short press → `toggle` relay `button.relay` (or `pulse`, configurable: `toggle` | `pulse` | `none`),
  hold 10 s → setup AP for 5 min. Debounce and long-press state machine ported from the reference `buttons.cpp`,
  without double click and combos.

### 4.3 Status LED (`src/hw/led.*`)

Single LED, priority from top to bottom:

| State | Pattern |
|---|---|
| Identify | Fast blink, 10 s |
| Setup AP open | Double blink |
| No WiFi | Blink 2 Hz |
| A health channel fails | Short flash every 2 s |
| Ready | Mirrors relay 1 (`led.mode = relay`, default) or off (`led.mode = off`) |

The LED can be disabled completely (`led.enabled = false`). On the old ESP-01 it sits on TX (GPIO1, not usable with
the `lctech` driver); with two GPIO relays GPIO2 is taken by relay 2.

### 4.4 Setup AP without buttons

- No WiFi configured, or not connected for `wifi.setupApAfterMinutes` (default 3) → setup AP until connected
  (STA keeps retrying in the background, AP+STA mode)
- **Power cycle trick**: power off/on **4 times** within 10 s each → setup AP for 5 min. Counter in RTC memory is not
  enough for power loss, so a small boot counter file / EEPROM byte is used: incremented at boot, cleared after
  10 s uptime (2 flash writes per boot; acceptable)
- Also via button hold (if enabled), command `cmd/setup-ap`, CLI `setup-ap`
- SSID `ESP01-Relay-<id>`, fixed password `King2025` (as the reference), web UI at `http://192.168.4.1/`, captive redirect

## 5. Reporting State Changes

Replaces the reference's action engine with a fixed, cheap reporter:

Each report can be switched on and off on its own (web UI: Network tab, MQTT and PNMT cards; also `set` in the CLI):

| Report | Switch | Default |
|---|---|---|
| MQTT state `<base>/relay/<n>/state` = `ON` / `OFF` (retained), on every change and after each (re)connect | `mqtt.publishState` | on |
| MQTT event `<base>/relay/<n>/event` = `{"relay":n,"state":"on","source":"pnmt","count":n}` (not retained) | `mqtt.publishEvents` | off |
| PNMT EVENT: channel `pnmt.eventChannel + n - 1` (default 1 for relay 1, 2 for relay 2), code `pnmt.codeOn` (default 1001) or `pnmt.codeOff` (default 1000), message from the template `pnmt.eventMessage` (default `{state} by {source}`) | `pnmt.events` | off |

- Additionally per protocol, `mqtt.eventSources` / `pnmt.eventSources` limit which sources are reported
  (e.g. without `timer` and `boot`; default all).
- With `mqtt.publishState` off, the HA `switch` is announced in optimistic mode (no state topic); the web UI shows a
  hint for that. Polling `get/state` over MQTT or PNMT works independently of these switches.
- Switching a report off only stops new reports; PNMT EVENTs already queued are still delivered (or dropped with
  `pnmt.enabled = false`).
- Template placeholders (subset of the reference, `lib/relaycore`): `{state}` `{source}` `{relay}` `{name}` `{device}`
  `{id}` `{ip}` `{rssi}` `{uptime}` `{count}`.

## 6. Protocols

### 6.1 Command dispatcher (`src/app/commands.*`)

One table for MQTT (`<base>/cmd/<path>` without the leading `cmd/`, e.g. `<base>/cmd/reboot`, `<base>/cmd/get/state`), PNMT (`<path> <arg>`), and CLI (`cmd <path> [arg]`), as in the reference:

| Command | Result |
|---|---|
| `cmd/relay[/<n>] <on\|off\|toggle>` | `ON` / `OFF`; also accepts `1/0`, `true/false`; without `/<n>` relay 1 |
| `cmd/pulse[/<n>] [seconds]` | `OK`; default the relay's `pulseSeconds`, 1–3600 |
| `cmd/reboot` | `OK`, restart with BOOT reason 5 |
| `cmd/identify [seconds]` | `OK`; LED fast blink |
| `cmd/setup-ap` | `OK`; setup AP for 5 min |
| `get/state` | JSON `{relays: [{relay, name, state, source, ago, offIn, pulse, switches, onSeconds, failsafe}]}` |
| `get/info` | JSON `{version, uptime, ip, rssi, heap, mqtt, pnmt, reset}` |
| `ping` | `pong` |

STATUS values as in the reference (0 OK, 1 unknown, 2 invalid argument, 3 failed, 128 commands disabled).

### 6.2 MQTT (`src/net/mqtt_service.*`)

PubSubClient `^2.8`, **in the main loop** (no task), buffer 768 bytes (discovery payloads), base topic `relay/<id>`:

| Topic | Dir | Payload |
|---|---|---|
| `<base>/status` | → | `online` / `offline` (retained, LWT) |
| `<base>/relay/<n>/state` | → | `ON` / `OFF` (retained), if `publishState` (§5) |
| `<base>/relay/<n>/event` | → | JSON per change, if `publishEvents` (§5) |
| `<base>/relay/<n>/set` | ← | `ON` / `OFF` / `TOGGLE` (HA `switch` command topic) |
| `<base>/relay/<n>/pulse` | ← | seconds (empty = default) |
| `<base>/telemetry` | → | JSON rssi, ip, uptime, heap, pnmt, relays (every 60 s) |
| `<base>/cmd/#` | ← | §6.1, result on `<base>/result` |

HA discovery (default on): one `switch` entity and one pulse `button` per relay (entities of unused relays are
removed), `button` entities for
reboot and identify, sensors RSSI / uptime / PNMT state. Discovery messages are published one by one from the loop
(one per `loop()` pass) and built into a reused buffer, to keep the heap peak low.

### 6.3 PNMT-UDP (`src/net/pnmt_client.*`, `lib/pnmt`)

Port the reference client and codec with these changes:

- **HMAC-SHA1**: the reference uses mbedTLS. On the ESP8266 the small SHA-1/HMAC implementation from the reference's
  native tests (`test/test_pnmt`) moves into `lib/pnmt/src/sha1.*` and is used by firmware and tests
  (no BearSSL hash dependency, ~1.5 KB)
- No `pnmt-dns` task: DNS through `WiFi.hostByName()` with timeout, cached until a send fails
- Frame counter in `/pnmt.cnt` on LittleFS instead of NVS: store `FCNT + 64` at start and every 64 packets
  (spec allows up to 16,384 ahead) → with a 60 s heartbeat one write per hour; LittleFS wear levelling spreads it
- EVENT queue depth 4 (reference: 8), retry with back-off unchanged (`eventRetryBaseSeconds`, `eventRetryMaxSeconds`,
  `eventRetryMinutes`); a newer state change replaces a still pending EVENT of the same channel (only the latest state
  matters for a relay)
- BOOT reason from `ESP.getResetInfoPtr()`: `REASON_DEFAULT_RST` → 1, `REASON_WDT_RST` / `REASON_SOFT_WDT_RST` → 2,
  `REASON_EXCEPTION_RST` → 128, `REASON_SOFT_RESTART` → 4 (or 5 if a command reboot marker is set in RTC memory),
  `REASON_EXT_SYS_RST` → 0. BOOT info = firmware version + relay states, e.g. `1.0.0 relays 10`
- Suites NONE and HMAC-SHA1/64, as in the reference

### 6.4 HTTP / REST API (`src/net/web_portal.*`)

`ESP8266WebServer`, optional basic auth (user `admin`), UI from PROGMEM (gzip).

| Method | Path | Purpose |
|---|---|---|
| GET | `/api/status` | Device, WiFi, MQTT, PNMT (incl. pending EVENTs), relay state, counters |
| GET / PUT | `/api/config` | Read (masked) / validate, save, apply |
| GET | `/api/relay` | `{relays: [...]}` as `get/state` |
| POST | `/api/relay?relay=<n>&state=on\|off\|toggle` / `?relay=<n>&pulse=5` | Switch (`relay` default 1) |
| GET | `/api/wifi/scan` | Scan (async: `WiFi.scanNetworks(true)`, the UI polls) |
| POST | `/api/identify`, `/api/setup-ap` | LED identify / setup AP |
| POST | `/api/pnmt?action=heartbeat\|reset-counter` | As the reference |
| POST | `/api/ota` | Firmware update (multipart, `Update` from the core) |
| POST | `/api/reboot`, `/api/factory-reset` | Device actions |

Switching only with POST (no GET side effects). Integrations that can only send GET use MQTT or PNMT.

### 6.5 Serial CLI (`src/app/cli.*`)

Yes, ported from the reference: 115200 baud, line based with echo and backspace, `help` lists the commands.
Useful for the first setup over a USB-serial adapter (ESP-01 programmer) and for debugging without WiFi.

| Command | Purpose |
|---|---|
| `help` | List commands |
| `version` | Firmware name and version |
| `status` | WiFi, IP, MQTT, PNMT, relay state, heap (free / largest block), reset reason, uptime |
| `relay [n] on\|off\|toggle`, `pulse [n] [s]` | Switch (source `cli`) |
| `wifi scan`, `wifi <ssid> [password]` | Scan / set WiFi and connect |
| `get [key]`, `set <key> <value>` | Dotted config keys as in `/api/config`, e.g. `set mqtt.host 192.168.1.10`, `set pnmt.events true`; same validation as the web UI, saved immediately |
| `config export\|import` | Config as one JSON line (secrets in clear text, only over serial) |
| `pnmt heartbeat\|reset-counter\|events` | As the reference |
| `cmd <path> [arg]` | Any command of the dispatcher (§6.1) |
| `identify`, `setup-ap`, `reboot`, `factory-reset yes` | Device actions |

Reduced compared to the reference: no `presses`, no `net dns` / `net tcp` diagnostics (can come back if flash allows).
Log output (`[wifi]`, `[mqtt]`, `[pnmt]`, `[relay]` prefixes) goes to the same port.

Restrictions from the shared UART pins:

- Driver `lctech`: the UART carries the relay protocol, the CLI and the log are **off** (config only via web UI)
- Button on GPIO3 (RX) enabled: the CLI can no longer read input, the log stays on (TX)
- Build flag `-DRELAY_NO_CLI` removes the CLI completely if flash gets tight (§10)

## 7. Health, Watchdog, Reboot Policy

- ESP8266 software watchdog (~3 s) and hardware watchdog (~8 s) instead of the 30 s task watchdog: every step in `loop()`
  must stay short (see §3). Long work (OTA write, config save) calls `yield()`.
- Health channels, each optional: **MQTT connection**, **PNMT heartbeat answered**, **HTTP heartbeat** (only with
  build flag `-DRELAY_HTTP_HEARTBEAT`, same `{"success": true}` check as the reference; off by default to save
  ~15 KB `HTTPClient`)
- Reboot policy as the reference: WiFi configured and disconnected for `wifi.rebootAfterMinutes` (default 5), or all
  enabled health channels failed for `health.rebootAfterMinutes` (default 20, 0 = off). Not while the setup AP has a
  client or an OTA upload runs. The relay state survives the reboot through RTC memory (no click on soft reset:
  the output is restored before anything else in `setup()`).
- Heap monitoring: free heap and largest free block in `/api/status` and telemetry; reboot if the largest free block
  stays below 4 KB for 1 min (fragmentation guard).

## 8. Configuration

`/config.json` on LittleFS with `/config.bak.json` (atomic write + backup, reference `config.cpp`).
Secrets masked as `********` in `GET /api/config`. Strings in the config structs are **fixed `char` arrays**
(e.g. `char host[64]`) instead of `String`, to avoid heap fragmentation; the limits are part of the validation.

```json
{
  "wifi":   { "ssid": "", "password": "", "hostname": "relay-a1b2c3",
              "setupApAfterMinutes": 3, "rebootOnLoss": true, "rebootAfterMinutes": 5 },
  "web":    { "password": "" },
  "relay":  { "driver": "gpio", "count": 1, "activeLow": true, "baud": 115200,
              "failsafe": "none", "failsafeMinutes": 10,
              "channels": [
                { "name": "Relay 1", "pin": 0, "powerOn": "off", "autoOffSeconds": 0, "pulseSeconds": 1, "maxOnMinutes": 0 },
                { "name": "Relay 2", "pin": 2, "powerOn": "off", "autoOffSeconds": 0, "pulseSeconds": 1, "maxOnMinutes": 0 },
                { "name": "Relay 3", ... }, { "name": "Relay 4", ... } ] },
  "button": { "enabled": false, "pin": 3, "relay": 1, "action": "toggle" },
  "led":    { "enabled": true, "pin": 2, "activeLow": true, "mode": "relay" },
  "mqtt":   { "enabled": false, "host": "", "port": 1883, "user": "", "password": "",
              "baseTopic": "relay/a1b2c3", "discovery": true, "discoveryPrefix": "homeassistant",
              "publishState": true, "publishEvents": false, "eventSources": ["web","api","mqtt","pnmt","button","cli","timer","failsafe"] },
  "pnmt":   { "enabled": false, "host": "", "port": 5028, "deviceId": 0, "suite": "hmac-sha1-64",
              "key": "", "heartbeatSeconds": 60, "requestAck": true, "responseTimeoutMs": 2000,
              "allowCommands": true, "events": false, "eventChannel": 1, "codeOn": 1001, "codeOff": 1000,
              "eventMessage": "{state} by {source}", "eventSources": ["web","api","mqtt","pnmt","button","cli","timer","failsafe"],
              "eventRetryBaseSeconds": 5, "eventRetryMaxSeconds": 300, "eventRetryMinutes": 30 },
  "health": { "httpHeartbeatUrl": "", "httpHeartbeatSeconds": 120, "rebootAfterMinutes": 20 }
}
```

Limits: hostnames ≤ 32, topics ≤ 64, passwords ≤ 64, relay names ≤ 24, URL ≤ 128, PNMT message template ≤ 64 bytes.
Numbers are integers (the firmware is built without floating-point JSON support).
The JSON document for parse/serialize is created on demand (no global `JsonDocument`), about 2 KB peak.
The PNMT frame counter and the relay state live in their own files, so config import / factory reset keep them.

## 9. Web Interface

Single page `web/index.html`, gzipped into `src/web/index_html.h` by `tools/embed_web.py` (reference, verbatim).
Same look (dark theme, tabs, `api()`, `toast()`, `kv()` helpers). Target **≤ 10 KB gzipped** (reference: 13 KB):
the Buttons tab with action editors and LED pattern editors is the biggest part and is dropped.

| Tab | Content |
|---|---|
| **Status** | Per relay: big ON/OFF switch, pulse button with seconds field, last change (source, ago), pulse/auto-off countdown; device, WiFi, MQTT, PNMT (badge, counters, pending EVENTs), heap |
| **Relays** | Board (driver, count, polarity, baud), failsafe; per relay: name, GPIO, power-on state, auto-off, pulse default, max on-time; button and LED settings |
| **Network** | WiFi (scan, connect, hostname), MQTT (incl. switches for state / event reports and sources), PNMT card from the reference (incl. heartbeat now / reset counter, EVENT switch, event codes and sources, command cheat sheet), HTTP heartbeat (only shown if built in) |
| **System** | Web password, OTA update, config export/import, factory reset, reboot, identify |

The UI polls `/api/status` every 2 s while visible (no WebSocket, saves code and a socket).

## 10. Build and Flash Budget

See `platformio.ini`: `espressif8266@4.2.1` (Arduino core 3.1.2), board `esp01_1m`, `eagle.flash.1m64.ld`
(two OTA slots of ~470 KB + 64 KB LittleFS), lwIP low-memory variant, `VTABLES_IN_FLASH`, ArduinoJson without
doubles / 64-bit integers / std::string. Environments: `esp01_1m` (default), `esp01_1m_http` (with the HTTP
heartbeat), `native` (host tests).

Measured (2026-12-08, `firmware.bin`):

| Build | Image | Notes |
|---|---|---|
| Libraries only (WiFi, web server, mDNS, LittleFS, ArduinoJson, PubSubClient, UDP) | 370 KB | baseline sketch |
| `esp01_1m` (default, all features) | **468.6 KB** | static RAM 37.8 KB, UI 10.7 KB gzipped |
| `-DRELAY_NO_CLI` | 456.4 KB | −12 KB |
| `-DRELAY_NO_MDNS` | 448.0 KB | −20.6 KB |
| `esp01_1m_http` | 475.9 KB | +7 KB |

The hard OTA limit is ~481 KB (two images in 940 KB); `tools/ota.sh` refuses larger images. The default build leaves
about 12 KB for growth. If more is needed, in this order: `-DRELAY_NO_MDNS` (UI then by IP / router DNS name),
`-DRELAY_NO_CLI`, replace LittleFS with an EEPROM sector plus CRC (`eagle.flash.1m.ld`). Two-step OTA via a minimal
image (as Tasmota) is out of scope.

## 11. Source Layout

```
src/
  main.cpp                 app::setup() / app::loop()
  version.h                FIRMWARE_VERSION "1.0.0"
  app/
    app.*                  orchestration, telemetry, HA discovery, mDNS, restart + BOOT reason   (ref, adapted)
    config.*               config structs (char arrays), JSON, validation, LittleFS + backup     (ref, adapted)
    commands.*             command dispatcher (MQTT / PNMT / CLI)                                (ref skeleton, new table)
    relay.*                relay controller, 1-4 channels: state, timers, limits, persistence    (new)
    button.*               optional button                                                       (from ref buttons.cpp)
    reporter.*             MQTT state + PNMT EVENT on change                                     (new, replaces actions.*)
    health.*               health channels, reboot policy, heap guard                            (ref, adapted)
    cli.*                  serial CLI (reduced)                                                  (ref, adapted)
    rtc_state.*            RTC user memory: relay states + hardware, reboot marker               (new)
    log.*                  serial log with PSTR format strings, off when the UART is busy        (new)
  hw/
    relay_driver.*         gpio (1-2) / lctech (1-4)                                             (new)
    led.*                  single LED patterns                                                   (new, small)
  net/
    wifi_manager.*         STA + setup AP (ESP8266WiFi)                                          (ref, ported)
    mqtt_service.*         PubSubClient in the loop                                              (ref, de-tasked)
    pnmt_client.*          PNMT node + EVENT queue                                               (ref, ported)
    web_portal.*           REST API, embedded UI, OTA, basic auth (ESP8266WebServer)             (ref, ported)
  web/index_html.h         generated
lib/pnmt/                  PNMT codec + SHA-1/HMAC                                               (ref + sha1 from tests)
lib/relaycore/             templates, back-off, command argument parsing, relay timer logic      (from ref lib/twobtn)
test/test_pnmt/            native codec tests                                                    (ref)
test/test_relay/           native tests: relay state machine, argument parsing, templates, back-off (new)
web/index.html             single-page web UI
tools/embed_web.py, tools/ota.sh                                                                 (ref)
docs/Plan.md, docs/Development.md, docs/PNMT-UDP.md (copied from the reference)
```

The relay state machine (pulse, auto-off, max-on, failsafe, `last` persistence decisions) is written platform-independent
in `lib/relaycore` with an injected clock, so it is unit-tested on the host.

### Porting notes ESP32 → ESP8266

| Reference | ESP8266 |
|---|---|
| `WiFi.h`, `WebServer`, `ESPmDNS`, `HTTPClient` | `ESP8266WiFi.h`, `ESP8266WebServer`, `ESP8266mDNS`, `ESP8266HTTPClient` |
| `Preferences` (NVS) | Files on LittleFS (`/pnmt.cnt`, `/relay.st`, `/boot.cnt`) |
| `mbedtls/md.h` HMAC | `lib/pnmt/src/sha1.*` |
| `esp_random()` | `ESP.random()` |
| `esp_reset_reason()`, `RTC_NOINIT_ATTR` | `ESP.getResetInfoPtr()`, `ESP.rtcUserMemoryRead/Write` |
| `esp_task_wdt_*`, tasks, `std::mutex` | Removed: single loop, no locks needed |
| `Update` (ESP32) | `Update` (ESP8266 Updater), `Update.begin(maxSketchSpace)` |
| `std::vector<String>`, `String` in config | Fixed arrays / `char[]` |

## 12. Milestones

1. **Skeleton** — PlatformIO env, pinned platform, layout, `version.h`, relay driver + early power-on state in `setup()`,
   LED; build and **measure an empty WiFi + WebServer + LittleFS + ArduinoJson + PubSubClient image** to confirm §10
2. **Core** — config (char arrays, JSON, LittleFS + backup), RTC state, WiFi manager (STA, setup AP, power-cycle trick),
   restart/BOOT reasons
3. **Relay** — `lib/relaycore` state machine with native tests, controller, persistence, optional button
4. **Web** — portal, REST API, UI (Status, Relay, Network, System), OTA, basic auth; size check ≤ 10 KB gz
5. **MQTT** — service in the loop, state/set/pulse/telemetry, commands, HA discovery
6. **PNMT** — port codec + tests, SHA-1 move, client without tasks, EVENT on change with retry, commands
7. **Health** — health channels, reboot policy, heap guard, optional HTTP heartbeat
8. **Docs** — README (wiring, modules, setup, MQTT/PNMT/HTTP usage), `docs/Development.md` (build, flash budget, API)

## 13. Testing

- **Native** (`~/.platformio/penv/bin/pio test -e native`): PNMT codec incl. EVENT and the moved SHA-1; relay state
  machine (pulse, pulse while on, auto-off, max-on, failsafe, explicit on/off cancels pulse); command argument and
  relay channel parsing; templates; back-off; power-cycle counter. **Done: 79 tests pass.**
- **Build**: `pio run -e esp01_1m`, image size checked against the OTA limit in `tools/ota.sh` (fail above 470 KB)
- **On device** (ESP-01S relay v1.0, LC-Tech 2-relay board, if available 4-relay board):
  1. Fresh flash: setup AP comes up, WiFi set via UI, reachable at `relay-<id>.local`
  2. Relays switch from UI, REST, MQTT (`relay/<n>/set`), PNMT (`cmd/relay/2 on`), button; source shown correctly
  2a. LC-Tech 2-relay board: both channels, correct baud rate (115200 / 9600), state after ESP reset and after power-on
  3. Power-on state `off` / `on` / `last` after power loss and after soft reboot; no relay click on soft reboot
  4. Pulse, auto-off, max-on, failsafe (stop broker + PNMTD)
  5. PNMT: BOOT with reason, heartbeats, EVENT on change with the on/off codes, retry when PNMTD is down,
     only the latest state is delivered after a burst of toggles
  5a. Reports switched off one by one (`mqtt.publishState`, `mqtt.publishEvents`, `pnmt.events`, sources): nothing is sent
     for that report, the others keep working, HA switch falls back to optimistic mode
  5b. CLI: `status`, `relay toggle`, `set`/`get` with validation errors, `wifi`; CLI off with `lctech` and input off with the button on GPIO3
  6. HA: switch entity appears, follows the state, switches; availability on power loss (LWT)
  7. Power-cycle trick opens the setup AP; 3 cycles do not
  8. Heap stays stable over 24 h with MQTT + PNMT + UI polling (telemetry log)
  9. OTA via UI and `tools/ota.sh`; failed OTA (power cut) still boots the old image

## 14. Decisions and Open Questions

Decided (can be changed):

- **Target:** ESP-01S with 1 MB flash; 512 KB modules unsupported
- **Boards:** ESP-01S relay v1.0 / espRelay-ESP01S (1 relay, GPIO0) and LC-Tech serial boards with 1, 2 or 4 relays
  (fambach.net); 1–4 relay channels, numbered topics and commands
- **No outgoing actions** beyond MQTT state and PNMT EVENT; no HTTPS
- **Relay drivers:** `gpio` and `lctech` both built in
- **Setup AP:** fixed password `King2025` as in the reference; opened automatically and by 4 power cycles
- **Switching via HTTP only with POST**
- **Docs and code in English**, as in the reference

Open:

1. LC-Tech revisions that need an AT handshake (e.g. "WIFI CONNECTED" on the UART, some V3 boards) are not supported
   yet; to be checked with the actual board.
2. Is a local button wired (GPIO3/RX)? Implemented, off by default.
3. Is the optional HTTP heartbeat needed? Implemented behind `-DRELAY_HTTP_HEARTBEAT` (`esp01_1m_http`).
4. Failsafe: implemented in v1.0, off by default.
