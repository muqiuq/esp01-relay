#include "sha1.h"

#include <string.h>

namespace pnmt {

namespace {

struct Sha1 {
    uint32_t h[5];
    uint8_t block[64];
    size_t blockLen;
    uint64_t totalLen;
};

uint32_t rol32(uint32_t x, unsigned n) {
    return (x << n) | (x >> (32 - n));
}

void sha1Compress(uint32_t h[5], const uint8_t* p) {
    // 16-word ring buffer instead of w[80]: keeps the stack small on the ESP8266.
    uint32_t w[16];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<uint32_t>(p[4 * i]) << 24) | (static_cast<uint32_t>(p[4 * i + 1]) << 16) |
               (static_cast<uint32_t>(p[4 * i + 2]) << 8) | p[4 * i + 3];
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; ++i) {
        if (i >= 16) {
            w[i & 15] = rol32(w[(i - 3) & 15] ^ w[(i - 8) & 15] ^ w[(i - 14) & 15] ^ w[i & 15], 1);
        }
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5A827999;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDC;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6;
        }
        const uint32_t t = rol32(a, 5) + f + e + k + w[i & 15];
        e = d;
        d = c;
        c = rol32(b, 30);
        b = a;
        a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

void sha1Init(Sha1& s) {
    s.h[0] = 0x67452301;
    s.h[1] = 0xEFCDAB89;
    s.h[2] = 0x98BADCFE;
    s.h[3] = 0x10325476;
    s.h[4] = 0xC3D2E1F0;
    s.blockLen = 0;
    s.totalLen = 0;
}

void sha1Update(Sha1& s, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        s.block[s.blockLen++] = data[i];
        if (s.blockLen == 64) {
            sha1Compress(s.h, s.block);
            s.blockLen = 0;
        }
    }
    s.totalLen += len;
}

void sha1Final(Sha1& s, uint8_t out[20]) {
    const uint64_t bits = s.totalLen * 8;
    const uint8_t one = 0x80, zero = 0x00;
    sha1Update(s, &one, 1);
    while (s.blockLen != 56) {
        sha1Update(s, &zero, 1);
    }
    uint8_t lenBytes[8];
    for (int i = 0; i < 8; ++i) {
        lenBytes[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
    }
    sha1Update(s, lenBytes, 8);
    for (int i = 0; i < 5; ++i) {
        out[4 * i] = static_cast<uint8_t>(s.h[i] >> 24);
        out[4 * i + 1] = static_cast<uint8_t>(s.h[i] >> 16);
        out[4 * i + 2] = static_cast<uint8_t>(s.h[i] >> 8);
        out[4 * i + 3] = static_cast<uint8_t>(s.h[i]);
    }
}

}  // namespace

void sha1(const uint8_t* data, size_t len, uint8_t out[20]) {
    Sha1 s;
    sha1Init(s);
    sha1Update(s, data, len);
    sha1Final(s, out);
}

void hmacSha1(const uint8_t* key, size_t keyLen, const uint8_t* msg, size_t msgLen, uint8_t out[20]) {
    uint8_t k[64] = {};
    if (keyLen > sizeof(k)) {
        sha1(key, keyLen, k);
    } else if (keyLen > 0) {
        memcpy(k, key, keyLen);
    }
    uint8_t pad[64];
    uint8_t inner[20];
    Sha1 s;
    for (size_t i = 0; i < sizeof(pad); ++i) {
        pad[i] = static_cast<uint8_t>(k[i] ^ 0x36);
    }
    sha1Init(s);
    sha1Update(s, pad, sizeof(pad));
    sha1Update(s, msg, msgLen);
    sha1Final(s, inner);
    for (size_t i = 0; i < sizeof(pad); ++i) {
        pad[i] = static_cast<uint8_t>(k[i] ^ 0x5C);
    }
    sha1Init(s);
    sha1Update(s, pad, sizeof(pad));
    sha1Update(s, inner, sizeof(inner));
    sha1Final(s, out);
}

}  // namespace pnmt
