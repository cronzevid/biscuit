#pragma once
#include <freertos/FreeRTOS.h>

#include <cstdint>

#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

// MAC Monitor: every Wi-Fi transmitter heard while hopping channels, with first/last seen,
// packet count and signal; flags newcomers and randomized (locally administered) MACs.
// Confirm hands the selected device to Fox Hunt.
class MacMonitorActivity final : public Activity {
 public:
  explicit MacMonitorActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("MacMonitor", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return true; }

  void heard(const uint8_t* mac, int8_t rssi, uint8_t channel);  // Wi-Fi task

  struct Entry {
    uint8_t mac[6];
    uint8_t channel;
    int8_t rssi;
    uint32_t packets;
    uint32_t firstSeenMs;
    uint32_t lastSeenMs;
  };

 private:
  static constexpr int CAPACITY = 64;
  Entry entries[CAPACITY] = {};
  int count = 0;
  portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

  Entry shown[CAPACITY] = {};  // render copy, newest first
  int shownCount = 0;
  int selected = 0;
  uint8_t channel = 1;
  unsigned long lastHopMs = 0;
  unsigned long lastRefreshMs = 0;
  bool radioUp = false;
  ButtonNavigator buttonNavigator;

  void refresh();
  void resume();
};
