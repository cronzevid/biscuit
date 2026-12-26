#pragma once
#include <freertos/FreeRTOS.h>

#include <cstdint>

#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

// Fox hunt: follow the signal of one device (Wi-Fi client or AP by its transmitter MAC, or a BLE
// device) and walk toward it. Targets come from the target cache (Full Sweep, scans) or from
// MAC Monitor.
class FoxHuntActivity final : public Activity {
 public:
  explicit FoxHuntActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("FoxHunt", renderer, mappedInput) {}
  // Start straight on a known target (channel 0 = unknown, hop until heard).
  FoxHuntActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, const uint8_t mac[6], bool ble,
                  uint8_t channel);

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return state == HUNTING; }

  void heard(int8_t rssi, uint8_t channel);  // from the Wi-Fi / BLE task
  const uint8_t* targetMac() const { return target.mac; }

 private:
  enum State { PICK, HUNTING };
  struct Candidate {
    uint8_t mac[6];
    bool ble;
    uint8_t channel;
    char label[40];
  };

  State state = PICK;
  static constexpr int MAX_CANDIDATES = 40;
  Candidate candidates[MAX_CANDIDATES] = {};
  int candidateCount = 0;
  int selected = 0;
  Candidate target{};
  bool preset = false;
  ButtonNavigator buttonNavigator;

  portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
  volatile int8_t lastRssi = -127;
  volatile uint32_t lastHeardMs = 0;
  volatile uint32_t packets = 0;
  float smoothed = -100.0f;
  float best = -127.0f;
  static constexpr int HISTORY = 96;
  int8_t history[HISTORY] = {};
  int historyCount = 0;
  volatile uint8_t channel = 1;
  volatile bool channelLocked = false;  // set from the Wi-Fi task when the target is heard
  unsigned long lastHopMs = 0;
  unsigned long lastSampleMs = 0;
  bool radioUp = false;

  void loadCandidates();
  void startHunt();
  void stopHunt();
  void renderPicker();
  void renderHunt();
};
