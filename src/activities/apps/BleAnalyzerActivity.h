#pragma once
#include <freertos/FreeRTOS.h>

#include <IBeacon.h>

#include <cstdint>

#include "activities/Activity.h"

// BLE Analyzer: what is advertising around you, by kind (phones/laptops by vendor, trackers,
// gadgets, beacons), the advert rate over time, and decoded iBeacons.
class BleAnalyzerActivity final : public Activity {
 public:
  explicit BleAnalyzerActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("BleAnalyzer", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return true; }

  enum Category : uint8_t {
    APPLE, MICROSOFT, SAMSUNG, GOOGLE, TRACKER, FLIPPER, META, FLOCK, IBEACON, EDDYSTONE, OTHER, CATEGORY_COUNT
  };
  void advert(const uint8_t* mac, Category category, int8_t rssi, const marauder::IBeaconPayload* beacon);  // BLE task
  static Category classify(const uint8_t* payload, size_t length, const char* name);

 private:
  enum View { OVERVIEW, BEACONS };
  struct Device {
    uint8_t mac[6];
    Category category;
    int8_t rssi;
    uint32_t lastSeenMs;
  };
  struct Beacon {
    marauder::IBeaconPayload payload;
    int8_t rssi;
    uint32_t lastSeenMs;
  };

  static constexpr int MAX_DEVICES = 96;
  static constexpr int MAX_BEACONS = 8;
  Device devices[MAX_DEVICES] = {};
  int deviceCount = 0;
  Beacon beacons[MAX_BEACONS] = {};
  int beaconCount = 0;
  volatile uint32_t adverts = 0;
  portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

  View view = OVERVIEW;
  static constexpr int HISTORY = 60;  // adverts/s, one per 2 s
  uint16_t rateHistory[HISTORY] = {};
  int historyCount = 0;
  uint32_t lastAdverts = 0;
  unsigned long lastSampleMs = 0;
  unsigned long lastRestartMs = 0;
  bool radioUp = false;

  void renderOverview();
  void renderBeacons();
};
