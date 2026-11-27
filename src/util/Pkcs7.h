#pragma once

#include <cstddef>
#include <cstdint>

// PKCS#7 padding helpers for 16-byte block ciphers (AES).
namespace Pkcs7 {

constexpr uint32_t BLOCK = 16;

// Size after padding. PKCS#7 always adds 1..16 bytes: a block-aligned input gets a full
// extra block, otherwise the last byte of the plaintext would be mistaken for padding.
constexpr uint32_t paddedSize(const uint32_t len) { return (len / BLOCK + 1) * BLOCK; }

// Fills buf[len, paddedSize(len)) with the pad value. buf must hold paddedSize(len) bytes.
inline void pad(uint8_t* buf, const uint32_t len) {
  const uint32_t total = paddedSize(len);
  const auto value = static_cast<uint8_t>(total - len);
  for (uint32_t i = len; i < total; i++) buf[i] = value;
}

// Returns the unpadded length, or -1 when the padding is malformed.
inline int32_t unpaddedSize(const uint8_t* buf, const uint32_t len) {
  if (len == 0 || len % BLOCK != 0) return -1;
  const uint8_t value = buf[len - 1];
  if (value == 0 || value > BLOCK) return -1;
  for (uint32_t i = 1; i <= value; i++) {
    if (buf[len - i] != value) return -1;
  }
  return static_cast<int32_t>(len - value);
}

}  // namespace Pkcs7
