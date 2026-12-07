#include "pnmt.h"

#include <string.h>

namespace pnmt {

namespace {

constexpr uint8_t kVersion = 1;
constexpr size_t kHmacSha1Length = 20;

// tag = first n bytes of HMAC(K, FCNT32 || P)
bool computeTag(const Node& node, uint32_t fcnt, const uint8_t* packet, size_t len, uint8_t* tag) {
    const size_t n = tagLength(node.suite);
    if (n == 0) {
        return true;
    }
    if (!node.hmac || len > kMaxDatagram) {
        return false;
    }
    uint8_t msg[4 + kMaxDatagram];
    msg[0] = static_cast<uint8_t>(fcnt >> 24);
    msg[1] = static_cast<uint8_t>(fcnt >> 16);
    msg[2] = static_cast<uint8_t>(fcnt >> 8);
    msg[3] = static_cast<uint8_t>(fcnt);
    memcpy(msg + 4, packet, len);
    uint8_t mac[kHmacSha1Length];
    node.hmac(node.key, kKeyLength, msg, 4 + len, mac);
    memcpy(tag, mac, n);
    return true;
}

bool isDownlinkType(uint8_t t) {
    return t >= 0x8;
}

}  // namespace

const char* parseResultName(ParseResult r) {
    switch (r) {
        case ParseResult::Ok: return "ok";
        case ParseResult::Malformed: return "malformed";
        case ParseResult::WrongType: return "wrong type";
        case ParseResult::WrongSuite: return "wrong suite";
        case ParseResult::WrongDevice: return "wrong device";
        case ParseResult::WrongCounter: return "wrong counter";
        case ParseResult::BadTag: return "bad tag";
    }
    return "?";
}

size_t tagLength(Suite suite) {
    return suite == Suite::HmacSha1_64 ? 8 : 0;
}

size_t idLength(uint32_t deviceId) {
    if (deviceId > 0xFFFFFF) {
        return 4;
    }
    if (deviceId > 0xFFFF) {
        return 3;
    }
    if (deviceId > 0xFF) {
        return 2;
    }
    return 1;
}

bool nodeValid(const Node& node) {
    if (node.deviceId == 0) {
        return false;
    }
    if (node.suite == Suite::None) {
        return true;
    }
    return node.suite == Suite::HmacSha1_64 && node.hmac != nullptr;
}

size_t buildUplink(const Node& node, Type type, uint32_t fcnt, bool ackRequested, const uint8_t* payload,
                   size_t payloadLen, uint8_t* out, size_t outCap) {
    const uint8_t t = static_cast<uint8_t>(type);
    if (!nodeValid(node) || isDownlinkType(t) || (payloadLen > 0 && !payload)) {
        return 0;
    }
    const size_t idLen = idLength(node.deviceId);
    const size_t tagLen = tagLength(node.suite);
    const size_t total = 2 + idLen + 2 + payloadLen + tagLen;
    if (total > kMaxDatagram || total > outCap) {
        return 0;
    }

    size_t n = 0;
    out[n++] = static_cast<uint8_t>((kVersion << 6) | (t << 2) | (idLen - 1));
    out[n++] = static_cast<uint8_t>((ackRequested ? 0x80 : 0x00) | static_cast<uint8_t>(node.suite));
    for (size_t i = idLen; i-- > 0;) {
        out[n++] = static_cast<uint8_t>(node.deviceId >> (8 * i));
    }
    out[n++] = static_cast<uint8_t>(fcnt >> 8);
    out[n++] = static_cast<uint8_t>(fcnt);
    if (payloadLen > 0) {
        memcpy(out + n, payload, payloadLen);
        n += payloadLen;
    }
    if (!computeTag(node, fcnt, out, n, out + n)) {
        return 0;
    }
    return n + tagLen;
}

size_t buildHeartbeat(const Node& node, uint32_t fcnt, bool ackRequested, uint8_t* out, size_t outCap) {
    return buildUplink(node, Type::Heartbeat, fcnt, ackRequested, nullptr, 0, out, outCap);
}

size_t buildBoot(const Node& node, uint32_t fcnt, bool ackRequested, uint8_t reason, const char* info,
                 uint8_t* out, size_t outCap) {
    uint8_t payload[1 + 64];
    size_t len = 0;
    payload[len++] = reason;
    if (info) {
        size_t infoLen = strnlen(info, sizeof(payload) - 1);
        // Never cut inside a UTF-8 sequence.
        while (infoLen > 0 && info[infoLen] != '\0' && (static_cast<uint8_t>(info[infoLen]) & 0xC0) == 0x80) {
            --infoLen;
        }
        memcpy(payload + len, info, infoLen);
        len += infoLen;
    }
    return buildUplink(node, Type::Boot, fcnt, ackRequested, payload, len, out, outCap);
}

size_t buildCmdResult(const Node& node, uint32_t fcnt, bool ackRequested, uint8_t cmdId, uint8_t status,
                      const uint8_t* result, size_t resultLen, uint8_t* out, size_t outCap) {
    uint8_t payload[kMaxDatagram];
    if (resultLen > sizeof(payload) - 2 || (resultLen > 0 && !result)) {
        return 0;
    }
    payload[0] = cmdId;
    payload[1] = status;
    if (resultLen > 0) {
        memcpy(payload + 2, result, resultLen);
    }
    return buildUplink(node, Type::CmdResult, fcnt, ackRequested, payload, 2 + resultLen, out, outCap);
}

size_t buildEvent(const Node& node, uint32_t fcnt, bool ackRequested, uint8_t channel, uint16_t code,
                  const uint8_t* message, size_t messageLen, uint8_t* out, size_t outCap) {
    uint8_t payload[kMaxDatagram];
    if (messageLen > sizeof(payload) - 3 || (messageLen > 0 && !message)) {
        return 0;
    }
    payload[0] = channel;
    payload[1] = static_cast<uint8_t>(code >> 8);
    payload[2] = static_cast<uint8_t>(code & 0xFF);
    if (messageLen > 0) {
        memcpy(payload + 3, message, messageLen);
    }
    return buildUplink(node, Type::Event, fcnt, ackRequested, payload, 3 + messageLen, out, outCap);
}

ParseResult parseDownlink(const Node& node, uint32_t uplinkFcnt, const uint8_t* in, size_t len, Downlink& out) {
    if (!in || len < kMinDatagram || len > kMaxDatagram || !nodeValid(node)) {
        return ParseResult::Malformed;
    }
    const uint8_t b0 = in[0];
    const uint8_t b1 = in[1];
    const uint8_t version = b0 >> 6;
    const uint8_t type = (b0 >> 2) & 0x0F;
    const size_t idLen = (b0 & 0x03) + 1;
    const bool ackFlag = (b1 & 0x80) != 0;
    const bool more = (b1 & 0x40) != 0;
    const uint8_t rsv = (b1 >> 4) & 0x03;
    const uint8_t suite = b1 & 0x0F;

    if (version != kVersion || rsv != 0 || ackFlag) {
        return ParseResult::Malformed;
    }
    if (type != static_cast<uint8_t>(Type::Ack) && type != static_cast<uint8_t>(Type::Command)) {
        return ParseResult::WrongType;
    }
    if (suite != static_cast<uint8_t>(node.suite)) {
        return ParseResult::WrongSuite;
    }
    if (idLen != idLength(node.deviceId)) {
        return ParseResult::WrongDevice;
    }
    const size_t tagLen = tagLength(node.suite);
    const size_t header = 2 + idLen + 2;
    if (len < header + tagLen) {
        return ParseResult::Malformed;
    }
    uint32_t id = 0;
    for (size_t i = 0; i < idLen; ++i) {
        id = (id << 8) | in[2 + i];
    }
    if (id != node.deviceId) {
        return ParseResult::WrongDevice;
    }
    const uint16_t counter = static_cast<uint16_t>((in[2 + idLen] << 8) | in[3 + idLen]);
    if (counter != static_cast<uint16_t>(uplinkFcnt & 0xFFFF)) {
        return ParseResult::WrongCounter;
    }
    const size_t payloadLen = len - header - tagLen;
    // A COMMAND carries CMD_ID plus at most 480 command bytes (spec section 7).
    if (type == static_cast<uint8_t>(Type::Command) && (payloadLen < 1 || payloadLen - 1 > kMaxCommand)) {
        return ParseResult::Malformed;
    }
    if (tagLen > 0) {
        uint8_t expected[8];
        if (!computeTag(node, uplinkFcnt, in, len - tagLen, expected) ||
            !equalConstantTime(expected, in + len - tagLen, tagLen)) {
            return ParseResult::BadTag;
        }
    }

    out = Downlink();
    out.type = static_cast<Type>(type);
    out.more = more;
    if (out.type == Type::Command) {
        out.cmdId = in[header];
        out.command = in + header + 1;
        out.commandLen = payloadLen - 1;
    }
    return ParseResult::Ok;
}

bool equalConstantTime(const uint8_t* a, const uint8_t* b, size_t len) {
    uint8_t diff = 0;
    for (size_t i = 0; i < len; ++i) {
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

bool parseKeyHex(const char* hex, uint8_t key[kKeyLength]) {
    if (!hex) {
        return false;
    }
    size_t digits = 0;
    uint8_t tmp[kKeyLength] = {};
    for (const char* p = hex; *p; ++p) {
        const char c = *p;
        if (c == ' ' || c == ':' || c == '-') {
            continue;
        }
        uint8_t v;
        if (c >= '0' && c <= '9') {
            v = static_cast<uint8_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            v = static_cast<uint8_t>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            v = static_cast<uint8_t>(c - 'A' + 10);
        } else {
            return false;
        }
        if (digits >= kKeyLength * 2) {
            return false;
        }
        tmp[digits / 2] = static_cast<uint8_t>(tmp[digits / 2] | (digits % 2 == 0 ? v << 4 : v));
        ++digits;
    }
    if (digits != kKeyLength * 2) {
        return false;
    }
    memcpy(key, tmp, kKeyLength);
    return true;
}

bool isValidUtf8(const uint8_t* s, size_t len) {
    size_t i = 0;
    while (i < len) {
        const uint8_t c = s[i];
        size_t extra;
        uint32_t cp;
        if (c < 0x80) {
            ++i;
            continue;
        } else if ((c & 0xE0) == 0xC0) {
            extra = 1;
            cp = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            cp = c & 0x07;
        } else {
            return false;
        }
        if (i + extra >= len) {  // continuation bytes i+1 .. i+extra must exist
            return false;
        }
        for (size_t k = 1; k <= extra; ++k) {
            const uint8_t cc = s[i + k];
            if ((cc & 0xC0) != 0x80) {
                return false;
            }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) ||
            cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            return false;
        }
        i += extra + 1;
    }
    return true;
}

}  // namespace pnmt
