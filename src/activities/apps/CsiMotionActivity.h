#pragma once
#include <freertos/FreeRTOS.h>

#include <CsiMotionModel.h>

#include <string>
#include <vector>

#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

// Motion sensing through walls from Wi-Fi channel state information: pick an access point,
// keep still while it calibrates, then changes in its signal's CSI mean someone is moving.
class CsiMotionActivity final : public Activity {
 public:
  explicit CsiMotionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("CsiMotion", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return state == MONITOR; }

  void enqueue(const int8_t* buf, uint16_t len, int8_t rssi, bool firstWordInvalid);  // Wi-Fi task

 private:
  enum State { SCANNING, PICK_AP, MONITOR, FAILED };
  struct Ap {
    std::string ssid;
    uint8_t bssid[6];
    uint8_t channel;
    int8_t rssi;
  };
  struct Sample {
    int8_t iq[128];  // C3 L-LTF only: 64 subcarriers x (imag, real)
    uint16_t length;
    int8_t rssi;
    bool firstWordInvalid;
    uint32_t timestampMs;
  };

  State state = SCANNING;
  std::vector<Ap> aps;
  int selected = 0;
  Ap target{};
  ButtonNavigator buttonNavigator;
  bool radioUp = false;

  static constexpr uint8_t QUEUE = 16;
  Sample queue[QUEUE];
  volatile uint8_t writeIndex = 0;
  uint8_t readIndex = 0;
  volatile uint32_t accepted = 0;
  volatile uint32_t dropped = 0;
  portMUX_TYPE queueMux = portMUX_INITIALIZER_UNLOCKED;

  CsiMotionModel model;
  unsigned long lastRenderMs = 0;

  void scanAps();
  bool startCsi();
  void stopCsi();
  void renderPicker();
  void renderMonitor();
};
