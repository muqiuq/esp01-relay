// PNMT-UDP v1 codec (subset): suites NONE and HMAC-SHA1/64, uplinks HEARTBEAT / EVENT / BOOT / CMD_RESULT,
// downlinks ACK / COMMAND. Spec: docs/PNMT-UDP.md (sections 2-7, 9).
//
// Platform-independent: no Arduino, no heap. The HMAC-SHA1 implementation is injected, so the
// firmware uses mbedTLS and the native unit tests use a reference implementation.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace pnmt {

constexpr size_t kMaxDatagram = 508;
constexpr size_t kMinDatagram = 5;
constexpr size_t kKeyLength = 16;
constexpr size_t kMaxCommand = 480;

enum class Suite : uint8_t {
    None = 0,
    HmacSha1_64 = 11,
};

enum class Type : uint8_t {
    Heartbeat = 0x0,
    Data = 0x1,
    Event = 0x2,
    CmdResult = 0x3,
    Boot = 0x4,
    Join = 0x5,
    Ota = 0x6,
    Ack = 0x8,
    Command = 0x9,
    JoinAccept = 0xA,
    OtaOffer = 0xB,
    OtaChunk = 0xC,
};

// BOOT REASON values (spec section 3).
enum BootReason : uint8_t {
    kBootUnknown = 0,
    kBootPowerOn = 1,
    kBootWatchdog = 2,
    kBootBrownout = 3,
    kBootSoftware = 4,  // software reset or update
    kBootCommand = 5,   // reset by a command
    kBootCrash = 128,   // device-specific: panic
};

// CMD_RESULT STATUS values (spec section 3; 128+ device-specific).
enum Status : uint8_t {
    kStatusOk = 0,
    kStatusUnknownCommand = 1,
    kStatusInvalidArgument = 2,
    kStatusFailed = 3,
    kStatusBusy = 4,
    kStatusCommandsDisabled = 128,
};

// Writes HMAC-SHA1(key, msg) (20 bytes) to out.
using HmacSha1Fn = void (*)(const uint8_t* key, size_t keyLen, const uint8_t* msg, size_t msgLen, uint8_t out[20]);

struct Node {
    uint32_t deviceId = 0;  // 1 .. 2^32-1
    Suite suite = Suite::HmacSha1_64;
    uint8_t key[kKeyLength] = {};
    HmacSha1Fn hmac = nullptr;  // required for HmacSha1_64
};

struct Downlink {
    Type type = Type::Ack;
    bool more = false;            // M flag: more commands are waiting
    uint8_t cmdId = 0;            // COMMAND only
    const uint8_t* command = nullptr;  // COMMAND only: the command bytes (points into the input buffer)
    size_t commandLen = 0;
};

enum class ParseResult : uint8_t {
    Ok,
    Malformed,     // length, VER, RSV, A flag, COMMAND without CMD_ID or over 480 command bytes
    WrongType,     // not ACK or COMMAND (uplink types, JOIN_ACCEPT, OTA)
    WrongSuite,    // not the uplink's suite
    WrongDevice,   // other device id
    WrongCounter,  // does not echo the uplink's counter
    BadTag,        // tag missing or wrong
};

const char* parseResultName(ParseResult r);

// Tag length in bytes for a suite (0 for NONE, 8 for HMAC-SHA1/64).
size_t tagLength(Suite suite);
// Bytes needed for the device id (1-4).
size_t idLength(uint32_t deviceId);
// True for a usable node configuration (id != 0, hmac set when the suite needs it).
bool nodeValid(const Node& node);

// Builds an uplink datagram. Returns its length, or 0 if it does not fit `outCap` / 508 bytes or the node is invalid.
size_t buildUplink(const Node& node, Type type, uint32_t fcnt, bool ackRequested, const uint8_t* payload,
                   size_t payloadLen, uint8_t* out, size_t outCap);

// Helpers for the uplinks this firmware sends.
size_t buildHeartbeat(const Node& node, uint32_t fcnt, bool ackRequested, uint8_t* out, size_t outCap);
size_t buildBoot(const Node& node, uint32_t fcnt, bool ackRequested, uint8_t reason, const char* info,
                 uint8_t* out, size_t outCap);
size_t buildCmdResult(const Node& node, uint32_t fcnt, bool ackRequested, uint8_t cmdId, uint8_t status,
                      const uint8_t* result, size_t resultLen, uint8_t* out, size_t outCap);
// EVENT: CHANNEL (1), CODE (2, big-endian), MESSAGE (UTF-8, may be empty).
size_t buildEvent(const Node& node, uint32_t fcnt, bool ackRequested, uint8_t channel, uint16_t code,
                  const uint8_t* message, size_t messageLen, uint8_t* out, size_t outCap);

// Validates a downlink against the uplink it answers (spec section 9 checklist) and decodes it.
// `uplinkFcnt` is the full 32-bit counter of that uplink.
ParseResult parseDownlink(const Node& node, uint32_t uplinkFcnt, const uint8_t* in, size_t len, Downlink& out);

// Constant-time comparison.
bool equalConstantTime(const uint8_t* a, const uint8_t* b, size_t len);

// Parses 32 hex characters into a 16-byte key. Returns false on bad input.
bool parseKeyHex(const char* hex, uint8_t key[kKeyLength]);

// True if the bytes are valid UTF-8 (no overlongs, no surrogates, max U+10FFFF).
bool isValidUtf8(const uint8_t* s, size_t len);

}  // namespace pnmt
