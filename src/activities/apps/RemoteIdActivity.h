#pragma once
#include <freertos/FreeRTOS.h>

#include <RemoteIdModel.h>

#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

// Drone Remote ID receiver (ASTM F3411 / EN 4709-002): Wi-Fi beacon + NAN and BLE adverts,
// listened to in turns since the C3 has one radio. Receive only.
class RemoteIdActivity final : public Activity {
 public:
  explicit RemoteIdActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("RemoteId", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return true; }

  // Called from the Wi-Fi and BLE host tasks.
  void ingest(const RemoteIdRecord& decoded, const uint8_t mac[6], RemoteIdTransport transport, int8_t rssi,
              uint8_t channel);

 private:
  enum Phase { WIFI, BLE };
  enum View { LIST, DETAIL };

  static constexpr size_t CAPACITY = 8;
  RemoteIdRecord records[CAPACITY];
  RemoteIdStore store{records, CAPACITY};
  RemoteIdRecord shown[CAPACITY];  // render task's copy (too big for its stack, kept off static RAM)
  portMUX_TYPE storeMux = portMUX_INITIALIZER_UNLOCKED;
  volatile bool dirty = false;

  Phase phase = WIFI;
  View view = LIST;
  unsigned long phaseStartMs = 0;
  unsigned long lastHopMs = 0;
  unsigned long lastHousekeepingMs = 0;
  unsigned long lastLogMs = 0;
  uint8_t hopStep = 0;
  uint8_t beaconChannel = 1;
  uint8_t channel = 6;
  int selected = 0;
  bool radioUp = false;
  ButtonNavigator buttonNavigator;

  void startWifi();
  void startBle();
  void stopRadio();
  void hop();
  void logUpdated(unsigned long now);
  void renderList();
  void renderDetail();
  size_t snapshot(RemoteIdRecord* out, size_t capacity);
};
