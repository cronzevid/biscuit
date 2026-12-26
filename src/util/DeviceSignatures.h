#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

// Radio signatures of gadgets worth noticing, after ESP32 Marauder's detectors
// (https://github.com/justcallmekoko/ESP32Marauder, MIT): Flipper Zero, Flock Safety
// cameras/batteries, Meta/Ray-Ban smart glasses (BLE adverts), Pwnagotchi and WiFi
// Pineapple-style rogue APs (Wi-Fi). Heuristics: a match means "look closer", not proof.
namespace signatures {

// Walk BLE AD structures: fn(type, data, length) for each one.
template <typename Fn>
inline void forEachAd(const uint8_t* payload, const size_t length, Fn fn) {
  for (size_t offset = 0; payload && offset + 1 < length;) {
    const size_t adLength = payload[offset];
    if (adLength == 0 || offset + adLength + 1 > length) break;
    fn(payload[offset + 1], payload + offset + 2, adLength - 1);
    offset += adLength + 1;
  }
}

// Flipper Zero advertises a 16-bit service UUID 0x3081/0x3082/0x3083 (black/white/clear body).
inline bool isFlipper(const uint8_t* payload, const size_t length) {
  for (size_t i = 0; payload && i + 1 < length; i++) {
    if ((payload[i] == 0x81 || payload[i] == 0x82 || payload[i] == 0x83) && payload[i + 1] == 0x30) return true;
  }
  return false;
}

inline bool containsNoCase(const char* haystack, const char* needle) {
  const size_t n = strlen(needle);
  for (; haystack && *haystack; haystack++) {
    size_t i = 0;
    while (i < n && haystack[i] && (haystack[i] | 0x20) == (needle[i] | 0x20)) i++;
    if (i == n) return true;
  }
  return false;
}

// Flock Safety (ALPR cameras, "Penguin" battery packs): Xuntong (0x09C8) or 0x034D maker data,
// their GATT service set, or their advertised names.
inline bool isFlock(const uint8_t* payload, const size_t length, const char* name) {
  bool matched = false;
  uint8_t services = 0;
  const auto serviceBit = [](const uint16_t id) -> uint8_t {
    switch (id) {
      case 0x3100: return 0x02;
      case 0x3200: return 0x04;
      case 0x3300: return 0x08;
      case 0x3400: return 0x10;
      case 0x3500: return 0x20;
      case 0x1809: return 0x40;
      case 0x1819: return 0x80;
      default: return 0;  // 0x180A (device info) alone is everywhere
    }
  };
  char advertised[32] = {};
  forEachAd(payload, length, [&](const uint8_t type, const uint8_t* data, const size_t len) {
    if ((type == 0x08 || type == 0x09) && !advertised[0]) {
      const size_t n = len < sizeof(advertised) - 1 ? len : sizeof(advertised) - 1;
      memcpy(advertised, data, n);
    } else if (type == 0xFF && len >= 2) {
      const uint16_t company = data[0] | (data[1] << 8);
      if (company == 0x09C8 || company == 0x034D) matched = true;
    } else if (type == 0x02 || type == 0x03) {
      for (size_t i = 0; i + 1 < len; i += 2) services |= serviceBit(data[i] | (data[i + 1] << 8));
    }
  });
  for (const char* n : {name, static_cast<const char*>(advertised)}) {
    if (!n || !*n) continue;
    for (const char* key : {"fs ext battery", "penguin", "pigvision", "flock", "bodyworn remote"}) {
      if (containsNoCase(n, key)) matched = true;
    }
  }
  return matched || services != 0;
}

// Meta / Luxottica (Ray-Ban, Oakley Meta glasses): company IDs or 16-bit service UUIDs, unless
// the advert also carries a common phone/laptop ID (Apple, Samsung, Microsoft).
inline bool isMetaGlasses(const uint8_t* payload, const size_t length) {
  static constexpr uint16_t META[] = {0xFD5F, 0xFEB7, 0xFEB8, 0x01AB, 0x058E, 0x0D53};
  static constexpr uint16_t BLOCKED[] = {0xFD5A, 0xFD69, 0x004C, 0x0006, 0xFEF3};
  bool meta = false;
  bool blocked = false;
  const auto check = [&](const uint16_t id) {
    for (const uint16_t m : META) meta |= id == m;
    for (const uint16_t b : BLOCKED) blocked |= id == b;
  };
  forEachAd(payload, length, [&](const uint8_t type, const uint8_t* data, const size_t len) {
    if (type == 0xFF && len >= 2) {
      check(data[0] | (data[1] << 8));
    } else if (type == 0x02 || type == 0x03 || type == 0x16) {
      for (size_t i = 0; i + 1 < len; i += 2) {
        check(data[i] | (data[i + 1] << 8));
        if (type == 0x16) break;  // service data: only its leading UUID
      }
    }
  });
  return meta && !blocked;
}

// Pwnagotchi beacons always come from DE:AD:BE:EF:DE:AD.
inline bool isPwnagotchi(const uint8_t* bssid) {
  static constexpr uint8_t MAC[6] = {0xDE, 0xAD, 0xBE, 0xEF, 0xDE, 0xAD};
  return bssid && memcmp(bssid, MAC, 6) == 0;
}

// Rogue-AP hardware by OUI (WiFi Pineapple and its usual radios); some only when the network is
// open (or only when protected), as in Marauder's Pineapple scan. Returns the vendor or nullptr.
inline const char* pineappleVendor(const uint8_t* bssid, const bool open) {
  enum : uint8_t { ALWAYS = 1, WHEN_OPEN = 2, WHEN_PROTECTED = 4 };
  struct Vendor {
    uint32_t oui;
    uint8_t when;
    const char* name;
  };
  static constexpr Vendor VENDORS[] = {
      {0x00C0CA, WHEN_OPEN, "Alfa"},          {0x001337, ALWAYS, "Orient Power"},
      {0x1CBFCE, WHEN_OPEN, "Shenzhen CXT"},  {0x0CEFAF, WHEN_OPEN, "IEEE RA"},
      {0x02C0CA, WHEN_PROTECTED, "Hak5"},     {0x021337, WHEN_PROTECTED, "Hak5"},
      {0x000A00, ALWAYS, "MediaTek"},         {0x000C43, ALWAYS, "MediaTek"},
      {0x000CE7, ALWAYS, "MediaTek"},         {0x0017A5, ALWAYS, "MediaTek"},
      {0x9CEFD5, ALWAYS, "Panda Wireless"},   {0x9CE5D5, ALWAYS, "Panda Wireless"},
      {0xDEADBE, ALWAYS, "spoofed"},
  };
  if (!bssid) return nullptr;
  const uint32_t oui = (static_cast<uint32_t>(bssid[0]) << 16) | (bssid[1] << 8) | bssid[2];
  for (const Vendor& v : VENDORS) {
    if (v.oui != oui) continue;
    if ((v.when & ALWAYS) || (open && (v.when & WHEN_OPEN)) || (!open && (v.when & WHEN_PROTECTED))) return v.name;
  }
  return nullptr;
}

}  // namespace signatures
