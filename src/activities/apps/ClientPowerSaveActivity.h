#pragma once
#include <freertos/FreeRTOS.h>

#include <WifiPm.h>
#include <esp_err.h>
#include <esp_wifi_types.h>

#include <string>
#include <vector>

#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

// Power management of OTHER Wi-Fi stations on one access point the user owns or may test: PM bit changes,
// PS-Poll, the AP's TIM announcements and buffered deliveries, all read passively from captured frames.
// Separate from Biscuit's own station power save (network/WifiPowerSave). Recordings go to /biscuit/logs.
class ClientPowerSaveActivity final : public Activity {
 public:
  explicit ClientPowerSaveActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("ClientPowerSave", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return state == MONITOR; }

  void onFrame(const wifipm::Frame& f, int8_t rssi, uint64_t tUs);  // Wi-Fi task
  void onUndecodable();                                              // Wi-Fi task

 private:
  enum State { SCANNING, PICK_AP, AUTHORIZE, MONITOR, FAILED };
  enum View { CLIENTS, CLIENT, AP_INFO };
  struct Ap {
    std::string ssid;
    uint8_t bssid[6];
    uint8_t channel;
    wifi_second_chan_t second;
    int8_t rssi;
    bool phy11n;
    bool phy11ax;
  };

  State state = SCANNING;
  View view = CLIENTS;
  std::vector<Ap> aps;
  Ap target{};
  int selected = 0;
  ButtonNavigator buttonNavigator;
  bool radioUp = false;
  bool sniffing = false;

  wifipm::Session session;  // written by the Wi-Fi task under mux
  wifipm::Session shown;    // copy for loop/render
  portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
  int order[wifipm::Session::MAX_CLIENTS] = {};  // shown clients: associated first, then most recent
  uint8_t focus[6] = {};
  bool hasFocus = false;

  // What the radio actually accepted, for the limitations screen.
  esp_err_t filterErr = ESP_OK;
  esp_err_t ctrlFilterErr = ESP_OK;
  esp_err_t channelErr = ESP_OK;
  esp_err_t psErr = ESP_OK;
  wifi_ps_type_t ownPs = WIFI_PS_NONE;

  bool recording = false;
  char recordPath[48] = {};
  uint32_t nextEventToWrite = 0;
  uint32_t lostEvents = 0;
  uint32_t step = 0;
  unsigned long lastRefreshMs = 0;

  void scanAps();
  bool startMonitor();
  void stopMonitor();
  void refresh();
  int focusIndex() const;
  void startRecording();
  void drainRecording();
  void stopRecording();
  void renderPicker();
  void renderAuthorize();
  void renderClients();
  void renderClient();
  void renderApInfo();
};
