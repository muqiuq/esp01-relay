# PNMT-UDP v1 (protocol reference)

**PNMT-UDP v1**: one datagram up, at most one down. A heartbeat is 5 to 13 bytes. The examples were built by PNMTD's own codec for this node: device id 3 (`03`), AES, AES-CMAC/32, AES-CCM/64.

- **Endpoint:** `localhost:5028` (UDP)
- **Largest datagram:** 508 bytes
- **Device id:** 3 (header bytes `03`)
- **Key family:** AES
- **Allowed suites:** AES-CMAC/32, AES-CCM/64
- **Exported:** 2026-11-12 23:58 from the PNMT admin (`<pnmt-admin>/sensors/<sensor-id>/protocol`) for a test node

> **Redacted copy:** the node's key and token were removed (`<KEY>` / `<TOKEN>` below). The worked examples were
> computed with that key, so their tags cannot be reproduced; the packet layout is what matters. This firmware only
> implements the suites NONE and HMAC-SHA1/64 (see [Plan.md §9](Plan.md#9-pnmt-udp)). Raw exports from the PNMT
> admin contain keys: keep them out of git (`.gitignore` ignores `docs/pnmt-udp-*.md`).

## 1. Exchange model

**Only the device starts an exchange.** Each accepted uplink opens exactly one response slot, used for an ACK or a COMMAND. PNMTD answers to the uplink's source address and port, within 100 ms, and never sends anything unsolicited: it does not know whether the device listens, and its NAT mapping may be gone. A command therefore waits for the node's next packet.

```
node                                              server
 │  uplink (HEARTBEAT, DATA, EVENT, …) ─────────────►│  validate, store, decide
 │◄─────────────── at most one downlink (ACK|COMMAND)│  within 100 ms
 │  (the receive window closes; the radio sleeps)    │
 ⋮  10 minutes later                                 ⋮
 │  uplink ─────────────────────────────────────────►│  a command was queued meanwhile
 │◄──────────────────────────────────── COMMAND      │
 │  CMD_RESULT ─────────────────────────────────────►│  the result is stored
 │◄──────────────────────────────────── ACK          │  (if asked for)
```

**No answer to anything invalid:** a packet that fails any check gets no response and causes no database write. There are no error responses, so there is nothing to probe ids or keys with, and nothing to reflect. A datagram is 5 to 508 bytes; larger ones are dropped.

## 2. Packet layout

All multi-byte fields are big-endian.

```
 Byte 0                          Byte 1
 7   6   5   4   3   2   1   0   7   6   5   4   3   2   1   0
┌───────┬───────────────┬───────┬───┬───┬───────┬───────────────┐
│  VER  │     TYPE      │  IDL  │ A │ M │  RSV  │     SUITE     │
└───────┴───────────────┴───────┴───┴───┴───────┴───────────────┘
┌───────────────────────────────────────────────────────────────┐
│ DEVICE ID   IDL+1 bytes (1–4), unsigned                       │
├───────────────────────────────────────────────────────────────┤
│ COUNTER     2 bytes: the low 16 bits of the frame counter     │
├───────────────────────────────────────────────────────────────┤
│ PAYLOAD     0–n bytes, by TYPE (encrypted with AES-CCM)       │
├───────────────────────────────────────────────────────────────┤
│ TAG         0, 4 or 8 bytes, by SUITE                         │
└───────────────────────────────────────────────────────────────┘
```

| Field | Bits | Meaning |
| --- | --- | --- |
| `VER` | 2 | `01` = v1. `00` is invalid (it rejects zero-filled junk), 10 and 11 are reserved. |
| `TYPE` | 4 | The packet type. The top bit is the direction: 0x0–0x7 uplink, 0x8–0xF downlink. |
| `IDL` | 2 | The device id's length minus one: 00 = 1 byte, 01 = 2, 10 = 3, 11 = 4. This node, id 3: `IDL 0`, id bytes `03`. The server answers with the length the device used. |
| `A` | 1 | Uplink: an acknowledgement is requested. Downlink: 0. |
| `M` | 1 | Downlink: more commands (or an update offer) are waiting. Uplink: 0. |
| `RSV` | 2 | Reserved, must be 0; a packet with them set is dropped. |
| `SUITE` | 4 | The security suite (section 4). |
| `DEVICE ID` | 8–32 | Assigned by PNMT, from 1; 0 is invalid. |
| `COUNTER` | 16 | Uplink: the low 16 bits of the frame counter. Downlink: the counter of the uplink it answers, echoed. |
| `PAYLOAD` | – | What remains after the header and the tag: there is no length field, UDP carries it. |
| `TAG` | – | The token or the truncated MAC. |

## 3. Packet types

| TYPE | Name | Dir | Payload |
| --- | --- | --- | --- |
| 0x0 | `HEARTBEAT` | ↑ | Empty, or a few status bytes. "I am alive": event 230. |
| 0x1 | `DATA` | ↑ | Opaque bytes in whatever format the device implements: event 232 with the payload as its message. |
| 0x2 | `EVENT` | ↑ | CHANNEL (1), CODE (2), MESSAGE (UTF-8, the rest): a PNMT event in binary form; alive (230) until channels come. |
| 0x3 | `CMD_RESULT` | ↑ | CMD_ID (1), STATUS (1), RESULT (the rest): the answer to a COMMAND. |
| 0x4 | `BOOT` | ↑ | REASON (1, optional), INFO (UTF-8, optional, such as the firmware version): a restart, event 231. |
| 0x5 | `JOIN` | ↑ | DEV_NONCE (4): starts a session; only the 64-bit MAC suites. |
| 0x6 | `OTA` | ↑ | UPDATE_ID (1), OP (1), ARG (the rest): fetch a chunk, decline, or report the outcome. |
| 0x8 | `ACK` | ↓ | Empty: acknowledges the uplink whose counter it echoes. |
| 0x9 | `COMMAND` | ↓ | CMD_ID (1), COMMAND (the rest, opaque). Acknowledges the uplink too; M = more waiting. |
| 0xA | `JOIN_ACCEPT` | ↓ | SERVER_NONCE (4): answers a JOIN. |
| 0xB | `OTA_OFFER` | ↓ | UPDATE_ID (1), SIZE (4), CHUNK (2), SHA256 (32), VERSION (UTF-8, the rest). |
| 0xC | `OTA_CHUNK` | ↓ | UPDATE_ID (1), OFFSET (4), DATA (the rest). OFFSET FFFFFFFF with no data: abort. |

EVENT needs at least 3 payload bytes, CMD_RESULT 2, JOIN exactly 4, OTA 2 (a GET exactly 6 or 8); shorter is malformed. Every type may use every suite the node allows: "encrypted DATA" is DATA with AES-CCM.

**BOOT REASON:** 0 unknown, 1 power on, 2 watchdog, 3 brown-out, 4 software reset or update, 5 reset by a command, 128–255 device-specific. **CMD_RESULT STATUS:** 0 OK, 1 unknown command, 2 invalid argument, 3 failed, 4 busy, 128–255 device-specific.

## 4. Security suites

The suite is chosen **per packet**, from the suites the node allows. A node has one 16-byte key, used with one family only (AES here), and a separate 4-byte token for TOKEN32. The suites this node allows are marked **allowed**.

| SUITE | Name | Tag | Payload | Replay protection | Intended for |
| --- | --- | --- | --- | --- | --- |
| 0 | `NONE` (weak) | 0 B | clear | no | Labs and closed networks; must be allowed explicitly. |
| 1 | `TOKEN32` (weak) | 4 B | clear | no | Shell scripts and MCUs without crypto. As safe as an http:// sensor URL. |
| 2 | `HMAC-SHA256/32` | 4 B | clear | yes | Signed heartbeats from Linux, scripts and ESP32. The default. |
| 3 | `HMAC-SHA256/64` | 8 B | clear | yes | A stronger signature, and JOIN for the HMAC-SHA256 family. |
| 4 | `AES-CMAC/32` · **allowed** | 4 B | clear | yes | MCUs with an AES engine (nRF, STM32, ESP32). LoRaWAN's MIC. |
| 5 | `AES-CMAC/64` | 8 B | clear | yes | A stronger signature, and JOIN for the AES family. |
| 6 | `AES-CCM/32` | 4 B | encrypted | yes | Encrypted packets, smallest. |
| 7 | `AES-CCM/64` · **allowed** | 8 B | encrypted | yes | Encrypted packets; recommended for encryption. |
| 8 | `HMAC-MD5/32` (legacy) | 4 B | clear | yes | Devices and libraries that only have MD5. Legacy. |
| 9 | `HMAC-MD5/64` (legacy) | 8 B | clear | yes | JOIN for the HMAC-MD5 family. Legacy. |
| 10 | `HMAC-SHA1/32` (legacy) | 4 B | clear | yes | Devices and libraries that only have SHA-1. Legacy. |
| 11 | `HMAC-SHA1/64` (legacy) | 8 B | clear | yes | JOIN for the HMAC-SHA1 family. Legacy. |

- **The response suite:** a downlink uses the suite its uplink came with, unless the node (or a single command) is set to another suite. JOIN_ACCEPT always uses the JOIN's suite; OTA downlinks use the response suite only if it is keyed.
- **MD5 and SHA-1 only as HMAC:** never `MD5(key ‖ packet)`, which could be extended without the key. Collisions do not break HMAC; at 32 or 64 bits the tag length bounds the strength.
- **32-bit tags:** a forgery succeeds with 2<sup>−32</sup> per attempt, and every attempt is a packet; rate limits and the rejected-packets warning make brute force impractical. Use 64-bit suites when commands matter.

## 5. Tags, encryption and nonces

`P` is every byte before the tag, `H` the header (bytes 0–1, id and counter), `FCNT32` the full 32-bit frame counter, big-endian (for a downlink: the uplink's), `K` the key or, after a JOIN, the session key.

| Suite | Tag |
| --- | --- |
| NONE | No tag |
| TOKEN32 | `TAG = TOKEN` |
| HMAC-SHA256/n, HMAC-SHA1/n, HMAC-MD5/n | `TAG = first n/8 bytes of HMAC-hash(K, FCNT32 ‖ P)` |
| AES-CMAC/n | `TAG = first n/8 bytes of AES-CMAC(K, FCNT32 ‖ P)` |
| AES-CCM/n | `(C, TAG) = AES-128-CCM(K, nonce N, aad H, PAYLOAD, tag n/8)`; the packet is `H ‖ C ‖ TAG` |

**The CCM nonce** (13 bytes): `DIR(1) ‖ DEVICE_ID(4, padded) ‖ FCNT32(4) ‖ 00 00 00 00`, DIR `00` up and `01` down. It is never reused: an uplink's FCNT32 is unique per key, each uplink gets at most one downlink, and a retransmission gets the stored response bytes, not a new encryption. The tag covers the header, so a changed type, flag, suite, id or counter fails as well.

## 6. Counter, replays, JOIN, ACKs

### Frame counter

- FCNT is 32 bits per node (or session), starts at 1, and increases for every *new* uplink; only the low 16 bits travel. The server rebuilds the full value as the one closest to the highest accepted one.
- Accepted: a counter up to 16,384 above the highest, or one of the 63 below it not seen yet (a 64-packet window, as in IPsec). Everything else is a replay.
- For NONE and TOKEN32 the counter only detects losses and restarts, unless the node has a keyed response suite. Replay protection can be switched off per node, for bench testing.
- **A device with keyed suites must never reuse a counter.** It persists FCNT (store `FCNT + 16` at start and every 16 packets, and continue from there) or uses JOIN at every start. An admin can reset the counter of a node that lost it.

### JOIN (session mode "JOIN required")

```
node                                                     server
 │ JOIN (suite 3/5/9/11, FCNT 0, DEV_NONCE = r1, root K) ─►│ verify, at most 1 JOIN per node per 10 s
 │◄──── JOIN_ACCEPT (SERVER_NONCE = r2, MAC with K)        │ SK = KDF(K, r1, r2), stored as pending
 │ HEARTBEAT (FCNT 1, tag with SK) ───────────────────────►│ pending verifies → active; HIGH = 1
```

- JOIN_ACCEPT's MAC takes DEV_NONCE in the place of FCNT32, which binds it to that JOIN. `SK = first 16 bytes of HMAC-hash(K, "PNMT-UDP1 SK" ‖ DEV_NONCE ‖ SERVER_NONCE)`, or for AES `AES-128-ECB(K, 01 ‖ DEV_NONCE ‖ SERVER_NONCE ‖ 00×7)`.
- The server keeps the active session and at most one pending one; a replayed JOIN only creates a pending session nobody can use. Without an answer, retry with a new DEV_NONCE after 10 s, 30 s, 60 s.

### Acknowledgements and retransmission

- ACK mode per node: never, on request (A = 1, the default), or always. A COMMAND replaces the ACK.
- With A = 1 and no valid answer within its window (about 2 s on Wi-Fi or LTE-M, up to 10 s on NB-IoT), a device may send the identical datagram again, at most twice. Within 5 minutes the server answers it with the stored response and does not process it twice; the same counter with other bytes is a replay.

## 7. Commands

- Every accepted uplink except JOIN and an OTA fetch is a delivery slot: one command per response, in the order they were queued. `M = 1`: another is waiting; the device may send a HEARTBEAT at once, and its CMD_RESULT opens the next slot too.
- `CMD_ID` is 8 bits per node and increases; at most 32 commands are open, so it is never ambiguous. **The device executes a CMD_ID at most once** and answers a repeat with its stored result.
- "Until a result arrives" re-sends the same bytes on later uplinks, at most the command's attempts; "fire and forget" sends once. A command not delivered by its expiry expires.
- A command goes out in the response suite: the uplink's by default, the node's or the command's own if set. At most 480 bytes, so the datagram stays at or below 508; under 64 is better for NB-IoT. The bytes are opaque to PNMT.

## 8. Firmware updates (OTA)

```
node                                                        server
 │ HEARTBEAT ────────────────────────────────────────────────►│ an update job waits for this node
 │◄──── OTA_OFFER (UPDATE_ID 3, SIZE 1,048,576, CHUNK 448, SHA256, "1.5.0")
 │ OTA GET (3, OFFSET 0) ────────────────────────────────────►│ state: downloading
 │◄────────────────────────────── OTA_CHUNK (3, 0, 448 bytes) │
 ⋮   2,341 chunks in all; a lost one is simply fetched again   ⋮
 │ OTA VERIFIED (3) ─────────────────────────────────────────►│ the SHA-256 matched on the device
 │ (installs, restarts)                                        │
 │ BOOT (REASON 4, "1.5.0") ─────────────────────────────────►│
 │ OTA APPLIED (3, "1.5.0") ─────────────────────────────────►│ state: applied
```

| OP | Name | ARG | Meaning |
| --- | --- | --- | --- |
| 0x01 | `GET` | OFFSET (4), LENGTH (2, optional) | Fetch bytes at OFFSET; answered with OTA_CHUNK. The first GET accepts the offer. |
| 0x02 | `DECLINE` | REASON (1) | 1 no space, 2 battery low, 3 busy, 4 already installed, 5 wrong target. |
| 0x03 | `VERIFIED` | – | All bytes are in and the SHA-256 matches; the device installs next. |
| 0x04 | `FAILED` | REASON (1) | 1 hash mismatch, 2 write error, 3 image rejected, 4 install failed, 5 rolled back. |
| 0x05 | `APPLIED` | VERSION (UTF-8) | The new image runs after the restart and passed its self-test. |

- OTA uplinks must use a keyed suite: a chunk is up to 25 times larger than its GET. Every chunk is authenticated with the node's key; over AES-CCM it is encrypted.
- The device fetches in any order, resumes after a restart at its first missing offset, and **must verify the SHA-256 of the whole image** before installing (and should let its bootloader verify the signature: PNMT checks neither content nor signature).
- A GET at or past SIZE gets an empty chunk; a GET for an update that is no longer open gets OFFSET FFFFFFFF: abort, discard the partial image.

## 9. Device checklist

- [ ] Persist FCNT (block reservation), or JOIN at every start.
- [ ] Never reuse a counter with a keyed suite, except for an identical retransmission.
- [ ] Listen after an uplink when an ACK was requested or commands are expected: a device that never listens gets no commands.
- [ ] Accept a downlink only if its type is a downlink type, its suite is the uplink's or the configured response suite, its echoed counter is the uplink's, and its tag verifies. Ignore everything else.
- [ ] Execute each CMD_ID once, and answer a repeat with the stored result.
- [ ] Send BOOT after a restart, with a reason (231 in PNMT) and the firmware version as INFO.
- [ ] Keep datagrams at or below 508 bytes, preferably below 100.
- [ ] Use the 64-bit suites if commands can do harm.
- [ ] OTA: verify the SHA-256 before installing, keep the old image until the new one passed its self-test, report VERIFIED, FAILED or APPLIED, resume at the first missing offset, and reserve larger counter blocks (256).

## 10. Worked examples for this node

### JOIN

The first packet after every start (session mode JoinRequired): DEV_NONCE A1 B2 C3 D4, the root key, counter 0.

```text
0000  54 05 03 00 00 A1 B2 C3  D4 79 46 9C 7A BE 49 6A  T········yF·z·Ij
0010  60                                                `
```

| Field | Offset | Bytes | Value |
| --- | --- | --- | --- |
| VER · TYPE · IDL | 0 | `54` | version 1, JOIN (0x5), 1-byte id |
| A · M · SUITE | 1 | `05` | AES-CMAC/64 (5) |
| DEVICE ID | 2 | `03` | 3 |
| COUNTER | 3+2 | `00 00` | 0 |
| DEV_NONCE | 5+4 | `A1 B2 C3 D4` | A1B2C3D4 |
| TAG | 9+8 | `79 46 9C 7A BE 49 6A 60` | AES-CMAC/64, verified |

```sh
echo 54 05 03 00 00 A1 B2 C3 D4 79 46 9C 7A BE 49 6A 60 | xxd -r -p | nc -u -w1 localhost 5028
```

### JOIN_ACCEPT

PNMTD's answer, SERVER_NONCE 01 02 03 04, bound to the JOIN by DEV_NONCE. Both sides derive the session key from the nonces.

```text
0000  68 05 03 00 00 01 02 03  04 A6 24 3A B9 A6 6F 65  h·········$:··oe
0010  23                                                #
```

| Field | Offset | Bytes | Value |
| --- | --- | --- | --- |
| VER · TYPE · IDL | 0 | `68` | version 1, JOIN_ACCEPT (0xA), 1-byte id |
| A · M · SUITE | 1 | `05` | AES-CMAC/64 (5) |
| DEVICE ID | 2 | `03` | 3 |
| COUNTER | 3+2 | `00 00` | 0 (the uplink's, echoed) |
| SERVER_NONCE | 5+4 | `01 02 03 04` | 01020304 |
| TAG | 9+8 | `A6 24 3A B9 A6 6F 65 23` | AES-CMAC/64, verified |

### HEARTBEAT, AES-CMAC/32, ACK requested

The usual packet: 230 "Alive" on the sensor, and an ACK because A is set.

```text
0000  40 84 03 00 01 DA 6E 7D  A4                       @·····n}·
```

| Field | Offset | Bytes | Value |
| --- | --- | --- | --- |
| VER · TYPE · IDL | 0 | `40` | version 1, HEARTBEAT (0x0), 1-byte id |
| A · M · SUITE | 1 | `84` | ACK requested, AES-CMAC/32 (4) |
| DEVICE ID | 2 | `03` | 3 |
| COUNTER | 3+2 | `00 01` | 1 |
| TAG | 5+4 | `DA 6E 7D A4` | AES-CMAC/32, verified |

```sh
echo 40 84 03 00 01 DA 6E 7D A4 | xxd -r -p | nc -u -w1 localhost 5028
```

### ACK

PNMTD's answer: the uplink's counter, echoed, under the same suite.

```text
0000  60 04 03 00 01 99 5D 25  F0                       `·····]%·
```

| Field | Offset | Bytes | Value |
| --- | --- | --- | --- |
| VER · TYPE · IDL | 0 | `60` | version 1, ACK (0x8), 1-byte id |
| A · M · SUITE | 1 | `04` | AES-CMAC/32 (4) |
| DEVICE ID | 2 | `03` | 3 |
| COUNTER | 3+2 | `00 01` | 1 (the uplink's, echoed) |
| TAG | 5+4 | `99 5D 25 F0` | AES-CMAC/32, verified |

### DATA "21.5C"

Custom data: event 232 with the payload as its message; the last DATA is kept with its bytes.

```text
0000  44 04 03 00 02 32 31 2E  35 43 1C 25 1D 52        D····21.5C·%·R
```

| Field | Offset | Bytes | Value |
| --- | --- | --- | --- |
| VER · TYPE · IDL | 0 | `44` | version 1, DATA (0x1), 1-byte id |
| A · M · SUITE | 1 | `04` | AES-CMAC/32 (4) |
| DEVICE ID | 2 | `03` | 3 |
| COUNTER | 3+2 | `00 02` | 2 |
| PAYLOAD | 5+5 | `32 31 2E 35 43` | 21.5C |
| TAG | 10+4 | `1C 25 1D 52` | AES-CMAC/32, verified |

```sh
echo 44 04 03 00 02 32 31 2E 35 43 1C 25 1D 52 | xxd -r -p | nc -u -w1 localhost 5028
```

### HEARTBEAT, a command waiting

A heartbeat without A: with a command queued, the response is the COMMAND anyway.

```text
0000  40 04 03 00 03 F9 89 08  20                       @······· 
```

| Field | Offset | Bytes | Value |
| --- | --- | --- | --- |
| VER · TYPE · IDL | 0 | `40` | version 1, HEARTBEAT (0x0), 1-byte id |
| A · M · SUITE | 1 | `04` | AES-CMAC/32 (4) |
| DEVICE ID | 2 | `03` | 3 |
| COUNTER | 3+2 | `00 03` | 3 |
| TAG | 5+4 | `F9 89 08 20` | AES-CMAC/32, verified |

```sh
echo 40 04 03 00 03 F9 89 08 20 | xxd -r -p | nc -u -w1 localhost 5028
```

### COMMAND, CMD_ID 1, 02 02 58

A queued command in the response slot of the next uplink; the bytes are the firmware's to interpret.

```text
0000  64 04 03 00 03 01 02 02  58 B6 4B 4D 9D           d·······X·KM·
```

| Field | Offset | Bytes | Value |
| --- | --- | --- | --- |
| VER · TYPE · IDL | 0 | `64` | version 1, COMMAND (0x9), 1-byte id |
| A · M · SUITE | 1 | `04` | AES-CMAC/32 (4) |
| DEVICE ID | 2 | `03` | 3 |
| COUNTER | 3+2 | `00 03` | 3 (the uplink's, echoed) |
| CMD_ID | 5 | `01` | 1 |
| COMMAND | 6+3 | `02 02 58` | hex:020258 |
| TAG | 9+4 | `B6 4B 4D 9D` | AES-CMAC/32, verified |

### CMD_RESULT, CMD_ID 1, OK

The device's answer: logged permanently with its bytes, and the command is completed.

```text
0000  4C 84 03 00 04 01 00 4F  4B 16 89 6E 04           L······OK··n·
```

| Field | Offset | Bytes | Value |
| --- | --- | --- | --- |
| VER · TYPE · IDL | 0 | `4C` | version 1, CMD_RESULT (0x3), 1-byte id |
| A · M · SUITE | 1 | `84` | ACK requested, AES-CMAC/32 (4) |
| DEVICE ID | 2 | `03` | 3 |
| COUNTER | 3+2 | `00 04` | 4 |
| CMD_ID | 5 | `01` | 1 |
| STATUS | 6 | `00` | 0 (OK) |
| RESULT | 7+2 | `4F 4B` | OK |
| TAG | 9+4 | `16 89 6E 04` | AES-CMAC/32, verified |

```sh
echo 4C 84 03 00 04 01 00 4F 4B 16 89 6E 04 | xxd -r -p | nc -u -w1 localhost 5028
```

### BOOT, power on, 1.0.0

After a restart: event 231, and INFO becomes the node's firmware version.

```text
0000  50 04 03 00 05 01 31 2E  30 2E 30 FB AF A7 D4     P·····1.0.0····
```

| Field | Offset | Bytes | Value |
| --- | --- | --- | --- |
| VER · TYPE · IDL | 0 | `50` | version 1, BOOT (0x4), 1-byte id |
| A · M · SUITE | 1 | `04` | AES-CMAC/32 (4) |
| DEVICE ID | 2 | `03` | 3 |
| COUNTER | 3+2 | `00 05` | 5 |
| REASON | 5 | `01` | 1 (power on) |
| INFO | 6+5 | `31 2E 30 2E 30` | 1.0.0 |
| TAG | 11+4 | `FB AF A7 D4` | AES-CMAC/32, verified |

```sh
echo 50 04 03 00 05 01 31 2E 30 2E 30 FB AF A7 D4 | xxd -r -p | nc -u -w1 localhost 5028
```

### DATA, AES-CCM/64 (encrypted)

The same data, encrypted: the payload on the wire is ciphertext.

```text
0000  44 07 03 00 06 24 71 E7  41 7E 65 09 74 AA 5D 84  D····$q·A~e·t·]·
0010  FC 17                                             ··
```

| Field | Offset | Bytes | Value |
| --- | --- | --- | --- |
| VER · TYPE · IDL | 0 | `44` | version 1, DATA (0x1), 1-byte id |
| A · M · SUITE | 1 | `07` | AES-CCM/64 (7) |
| DEVICE ID | 2 | `03` | 3 |
| COUNTER | 3+2 | `00 06` | 6 |
| PAYLOAD | 5+5 | `24 71 E7 41 7E` | encrypted |
| TAG | 10+8 | `65 09 74 AA 5D 84 FC 17` | AES-CCM/64, verified |

```sh
echo 44 07 03 00 06 24 71 E7 41 7E 65 09 74 AA 5D 84 FC 17 | xxd -r -p | nc -u -w1 localhost 5028
```

### OTA GET, update 3, offset 448

Firmware update: the device pulls the next chunk.

```text
0000  58 04 03 00 07 03 01 00  00 01 C0 F7 F8 47 26     X············G&
```

| Field | Offset | Bytes | Value |
| --- | --- | --- | --- |
| VER · TYPE · IDL | 0 | `58` | version 1, OTA (0x6), 1-byte id |
| A · M · SUITE | 1 | `04` | AES-CMAC/32 (4) |
| DEVICE ID | 2 | `03` | 3 |
| COUNTER | 3+2 | `00 07` | 7 |
| UPDATE_ID | 5 | `03` | 3 |
| OP | 6 | `01` | GET |
| ARG | 7+4 | `00 00 01 C0` | offset 448 |
| TAG | 11+4 | `F7 F8 47 26` | AES-CMAC/32, verified |

```sh
echo 58 04 03 00 07 03 01 00 00 01 C0 F7 F8 47 26 | xxd -r -p | nc -u -w1 localhost 5028
```

### OTA_CHUNK, 16 bytes at 448

PNMTD's answer (a real chunk carries up to the offer's CHUNK bytes).

```text
0000  70 04 03 00 07 03 00 00  01 C0 00 01 02 03 04 05  p···············
0010  06 07 08 09 0A 0B 0C 0D  0E 0F 04 39 1E 81        ···········9··
```

| Field | Offset | Bytes | Value |
| --- | --- | --- | --- |
| VER · TYPE · IDL | 0 | `70` | version 1, OTA_CHUNK (0xC), 1-byte id |
| A · M · SUITE | 1 | `04` | AES-CMAC/32 (4) |
| DEVICE ID | 2 | `03` | 3 |
| COUNTER | 3+2 | `00 07` | 7 (the uplink's, echoed) |
| UPDATE_ID | 5 | `03` | 3 |
| OFFSET | 6+4 | `00 00 01 C0` | 448 |
| DATA | 10+16 | `00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F` | 16 bytes |
| TAG | 26+4 | `04 39 1E 81` | AES-CMAC/32, verified |

## 11. Code

With this node's values (key and token replaced by placeholders). The suite is AES-CMAC/32. Any other packet: the packet builder on the node's protocol page in the PNMT admin, or `pnmtd udp send`.

### Python

```python
# PNMT-UDP v1 for node 3: Python 3.
import hmac, hashlib, socket, struct

SERVER = ('localhost', 5028)
DEV_ID = 3
KEY = bytes.fromhex('<KEY: 32 hex characters>')   # 16 bytes, from the PNMT admin
TOKEN = bytes.fromhex('<TOKEN: 8 hex characters>') # 4 bytes, for TOKEN32 (suite 1)
SUITE = 4                                          # AES-CMAC/32
HEARTBEAT, DATA, CMD_RESULT, BOOT = 0x0, 0x1, 0x3, 0x4

from cryptography.hazmat.primitives.cmac import CMAC          # pip install cryptography
from cryptography.hazmat.primitives.ciphers import algorithms

def tag(fcnt, pkt, length):
    c = CMAC(algorithms.AES(KEY))
    c.update(struct.pack('>I', fcnt) + pkt)                       # AES-CMAC(K, FCNT32 || P)
    return c.finalize()[:length]

def packet(ptype, fcnt, payload=b'', suite=SUITE, ack=False):
    idl = max(1, (DEV_ID.bit_length() + 7) // 8)                 # the id in 1-4 bytes
    pkt = bytes([0x40 | (ptype << 2) | (idl - 1), (0x80 if ack else 0) | suite])
    pkt += DEV_ID.to_bytes(idl, 'big') + struct.pack('>H', fcnt & 0xFFFF) + payload
    if suite == 0:
        return pkt                                               # NONE
    if suite == 1:
        return pkt + TOKEN                                       # TOKEN32
    return pkt + tag(fcnt, pkt, 8 if suite % 2 else 4)           # /64 suites have odd codes

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.settimeout(2)
fcnt = 1                                  # persist it: a keyed suite never reuses a counter
sock.sendto(packet(HEARTBEAT, fcnt, ack=True), SERVER)
try:
    answer, _ = sock.recvfrom(512)        # an ACK or a COMMAND: verify its tag before acting
    print(answer.hex(' '))
except socket.timeout:
    print('no answer')
```

### C

```c
/* PNMT-UDP v1 for node 3 (header bytes 03), AES-CMAC/32.
 * aes_cmac() comes from the platform: mbedTLS, ESP-IDF, the MCU's crypto engine. */
#define DEVICE_ID  3u
#define ID_LEN     1
#define SUITE      4        /* AES-CMAC/32 */
#define TAG_LEN    4
static const uint8_t KEY[16] = { /* <KEY>: the node's 16-byte key from the PNMT admin */ };

/* Builds an uplink into out (at most 508 bytes) and returns its length. */
size_t pnmt_uplink(uint8_t *out, uint8_t type, uint32_t fcnt, const uint8_t *payload, size_t len, bool ack)
{
    size_t n = 0;
    out[n++] = 0x40 | (type << 2) | (ID_LEN - 1);        /* VER 01, TYPE, IDL */
    out[n++] = (ack ? 0x80 : 0x00) | SUITE;               /* A, M = 0, RSV = 0, SUITE */
    for (int i = ID_LEN - 1; i >= 0; i--)
        out[n++] = (uint8_t)(DEVICE_ID >> (8 * i));       /* the id, big-endian */
    out[n++] = (uint8_t)(fcnt >> 8);                      /* the low 16 bits of FCNT */
    out[n++] = (uint8_t)fcnt;
    memcpy(out + n, payload, len);
    n += len;

    uint8_t msg[4 + 508], mac[32];
    msg[0] = fcnt >> 24; msg[1] = fcnt >> 16; msg[2] = fcnt >> 8; msg[3] = fcnt;   /* FCNT32 */
    memcpy(msg + 4, out, n);                                                       /* || P */
    aes_cmac(KEY, sizeof KEY, msg, 4 + n, mac);
    memcpy(out + n, mac, TAG_LEN);
    return n + TAG_LEN;
}

/* After sending: listen ~2 s (up to 10 s on NB-IoT) if A was set or commands are expected.
 * Accept a downlink only if
 *   ((in[0] >> 2) & 0x0F) >= 0x8                      a downlink type,
 *   (in[1] & 0x0F) is your SUITE or the response suite,
 *   its counter equals the uplink's (bytes 2 + ID_LEN, 3 + ID_LEN),
 *   and its tag, over the uplink's FCNT32 || the downlink's bytes, verifies.
 * COMMAND (0x9): in[2 + ID_LEN + 2] is CMD_ID; run each CMD_ID once, answer with CMD_RESULT (0x3). */
```

### Shell

```sh
# AES-CMAC and AES-CCM need more than a shell: use pnmtd udp send (the builder below prints the line),
# or the Python example with the cryptography package.
```
