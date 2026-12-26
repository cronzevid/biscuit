#pragma once

#include <freertos/FreeRTOS.h>
#include <ping/ping_sock.h>

#include <string>
#include <vector>

#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

class PingActivity final : public Activity {
 public:
  explicit PingActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("Ping", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return true; }

 private:
  enum State { TEXT_INPUT, PINGING, SUMMARY };

  State state = TEXT_INPUT;
  std::string targetHost;

  struct PingResult {
    bool success = false;
    unsigned long rttMs = 0;
  };

  std::vector<PingResult> results;
  static constexpr int MAX_DISPLAY_RESULTS = 5;
  static constexpr unsigned long PING_INTERVAL_MS = 2000;
  int totalSent = 0;
  int totalSuccess = 0;
  unsigned long minRtt = 0;
  unsigned long maxRtt = 0;
  unsigned long totalRtt = 0;

  // ICMP echo via the ESP-IDF ping session; its callbacks run on the ping task and hand
  // replies over through this small queue, drained by loop().
  esp_ping_handle_t pingHandle = nullptr;
  bool startedWifi = false;  // this screen brought Wi-Fi up, so it takes it down again
  portMUX_TYPE replyMux = portMUX_INITIALIZER_UNLOCKED;
  PingResult replies[8];
  int replyCount = 0;

  void askHost();
  bool startSession();
  void stopSession();
  void drainReplies();
  void pushReply(bool ok, uint32_t rttMs);
  static void onPingSuccess(esp_ping_handle_t handle, void* self);
  static void onPingTimeout(esp_ping_handle_t handle, void* self);
  void renderPinging() const;
  void renderSummary() const;
};
