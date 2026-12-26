#pragma once
#include <BlerpVerdict.h>

#include <cstdint>
#include <string>
#include <vector>

#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

// BLE re-pairing check (BLERP, NDSS 2026, Sacchetti & Antonioli; verdicts from ESP32 Marauder):
// connect to one of YOUR devices as a stranger, ask for security, and see whether it pairs or
// encrypts with an unknown peer without the owner's consent. One chosen device at a time.
class BlerpCheckActivity final : public Activity {
 public:
  explicit BlerpCheckActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("BlerpCheck", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  enum State { SCANNING, PICK, PROBING, RESULT };
  struct Device {
    std::string address;
    uint8_t addressType;
    std::string name;
    int8_t rssi;
  };

  State state = SCANNING;
  std::vector<Device> devices;
  int selected = 0;
  ButtonNavigator buttonNavigator;
  bool radioUp = false;
  marauder::BlerpProbeConclusion conclusion;
  marauder::BlerpProbeFacts facts;
  Device probed;

  void scan();
  void probe(const Device& device);
};
