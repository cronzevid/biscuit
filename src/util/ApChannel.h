#pragma once

#include <cstdint>

// Channel rules for the device's own soft-AP. 2.4 GHz only: the ESP32-C3 has no 5 GHz radio.
namespace apchannel {

struct Range {
  uint8_t first;
  uint8_t last;
};

// Regulatory window from wifi_country_t {schan, nchan}, clamped to the 2.4 GHz band.
inline Range rangeFor(const uint8_t schan, const uint8_t nchan) {
  const int first = schan < 1 ? 1 : schan;
  int last = first + (nchan ? nchan : 1) - 1;
  if (last > 14) last = 14;
  if (first > 14) return {14, 14};
  return {static_cast<uint8_t>(first), static_cast<uint8_t>(last)};
}

inline bool allowed(const Range r, const uint8_t ch) { return ch >= r.first && ch <= r.last; }

// Next/previous allowed channel, wrapping inside the window. An out-of-window channel snaps to the edge.
inline uint8_t step(const Range r, const uint8_t ch, const int dir) {
  if (!allowed(r, ch)) return dir < 0 ? r.last : r.first;
  if (dir > 0) return ch >= r.last ? r.first : ch + 1;
  if (dir < 0) return ch <= r.first ? r.last : ch - 1;
  return ch;
}

// How long a CSA switch may take: csaCount beacons of beaconTu * 1.024 ms each, plus one second of slack.
inline uint32_t switchTimeoutMs(const uint8_t csaCount, const uint16_t beaconTu) {
  return static_cast<uint32_t>(csaCount ? csaCount : 3) * (beaconTu ? beaconTu : 100) * 1024u / 1000u + 1000u;
}

}  // namespace apchannel
