#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>

// Hardware-independent pieces of TOTP (RFC 6238 / RFC 4226), shared by the TOTP and QR TOTP
// apps and covered by host unit tests. The HMAC-SHA1 itself stays in the apps (mbedtls).
namespace TotpCore {

constexpr uint8_t MIN_DIGITS = 6;
constexpr uint8_t MAX_DIGITS = 8;
constexpr uint8_t DEFAULT_DIGITS = 6;
constexpr uint8_t DEFAULT_PERIOD = 30;

// Decodes RFC 4648 base32 (case-insensitive). Spaces, '-' and '=' padding are skipped, as is
// any other non-alphabet character. Returns the number of bytes written (<= outLen).
inline int base32Decode(const char* input, uint8_t* output, const int outLen) {
  uint32_t buffer = 0;
  int bits = 0;
  int idx = 0;
  for (int i = 0; input[i] && idx < outLen; i++) {
    char c = input[i];
    int value;
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    if (c >= 'A' && c <= 'Z') {
      value = c - 'A';
    } else if (c >= '2' && c <= '7') {
      value = 26 + (c - '2');
    } else {
      continue;
    }
    buffer = ((buffer << 5) | static_cast<uint32_t>(value)) & 0x1FFFU;  // never need more than 13 bits
    bits += 5;
    if (bits >= 8) {
      bits -= 8;
      output[idx++] = static_cast<uint8_t>(buffer >> bits);
      buffer &= (1U << bits) - 1U;
    }
  }
  return idx;
}

// A secret the authenticator accepts: only base32 letters plus the separators base32Decode
// skips (space, '-', '='), and at least 80 bits of key (16 base32 letters), the shortest
// secret services hand out. Anything else would show a valid-looking but wrong code.
inline bool isValidSecret(const char* input) {
  int letters = 0;
  for (int i = 0; input[i]; i++) {
    char c = input[i];
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    if ((c >= 'A' && c <= 'Z') || (c >= '2' && c <= '7')) {
      letters++;
    } else if (c != ' ' && c != '-' && c != '=') {
      return false;
    }
  }
  return letters >= 16;
}

// RFC 4226 dynamic truncation of a 20-byte HMAC-SHA1 into a `digits`-digit code.
inline uint32_t truncate(const uint8_t hmac[20], const int digits) {
  const int offset = hmac[19] & 0x0F;
  const uint32_t binary = (static_cast<uint32_t>(hmac[offset] & 0x7F) << 24) |
                          (static_cast<uint32_t>(hmac[offset + 1]) << 16) |
                          (static_cast<uint32_t>(hmac[offset + 2]) << 8) | static_cast<uint32_t>(hmac[offset + 3]);
  uint32_t mod = 1;
  for (int i = 0; i < digits; i++) mod *= 10;
  return binary % mod;
}

// Big-endian 8-byte moving factor.
inline void counterBytes(uint64_t counter, uint8_t out[8]) {
  for (int i = 7; i >= 0; i--) {
    out[i] = static_cast<uint8_t>(counter & 0xFF);
    counter >>= 8;
  }
}

// Accounts are loaded raw from the SD card; repair values that would otherwise divide by zero
// (period) or overflow the code formatting (digits). Returns true if anything was changed.
inline bool sanitizeParams(uint8_t& digits, uint8_t& period) {
  bool changed = false;
  if (digits < MIN_DIGITS || digits > MAX_DIGITS) {
    digits = DEFAULT_DIGITS;
    changed = true;
  }
  if (period == 0) {
    period = DEFAULT_PERIOD;
    changed = true;
  }
  return changed;
}

// Without NTP/RTC the clock starts near 1970 and every code would be wrong.
constexpr bool clockLooksValid(const time_t now) { return now > 1600000000; }

}  // namespace TotpCore
