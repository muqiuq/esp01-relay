// Small SHA-1 (FIPS 180-4) and HMAC-SHA1 (RFC 2104), used as pnmt::HmacSha1Fn by the firmware and the
// native tests. No heap, about 1.5 KB of code; replaces mbedTLS / BearSSL on the ESP8266.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace pnmt {

void sha1(const uint8_t* data, size_t len, uint8_t out[20]);
void hmacSha1(const uint8_t* key, size_t keyLen, const uint8_t* msg, size_t msgLen, uint8_t out[20]);

}  // namespace pnmt
