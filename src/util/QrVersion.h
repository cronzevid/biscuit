#pragma once

#include <cstddef>

namespace QrVersion {

// Byte-mode data capacity (bytes) at ECC level LOW for versions 1..40 (ISO/IEC 18004 table 7).
// Byte mode is the worst case: the library only uses numeric/alphanumeric mode when every
// character qualifies, and those modes hold more.
constexpr size_t BYTE_CAPACITY_LOW[40] = {
    17,   32,   53,   78,   106,  134,  154,  192,  230,  271,  321,  367,  425,  458,
    520,  586,  644,  718,  792,  858,  929,  1003, 1091, 1171, 1273, 1367, 1465, 1528,
    1628, 1732, 1840, 1952, 2068, 2188, 2303, 2431, 2563, 2699, 2809, 2953,
};

// qrcode_initText keeps its codeword buffer on the caller's stack (a VLA that grows with the
// version) and QR codes are drawn from the 8 KB render task, so stay well below v40.
constexpr int MAX_VERSION = 25;
// Smallest version used, so short payloads keep the familiar size.
constexpr int MIN_VERSION = 4;

constexpr size_t maxPayload() { return BYTE_CAPACITY_LOW[MAX_VERSION - 1]; }

// Smallest version in [MIN_VERSION, MAX_VERSION] whose byte-mode capacity holds `len` bytes,
// or 0 if the payload is too long (callers truncate to maxPayload() first).
constexpr int pick(const size_t len) {
  for (int v = MIN_VERSION; v <= MAX_VERSION; v++) {
    if (len <= BYTE_CAPACITY_LOW[v - 1]) return v;
  }
  return 0;
}

}  // namespace QrVersion
