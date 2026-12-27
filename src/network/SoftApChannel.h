#pragma once

#include <cstdint>

#include "util/ApChannel.h"

// Channel of Biscuit's own SoftAP (WIFI_IF_AP), moved with the driver's 802.11 Channel Switch Announcement.
// ESP-IDF 5.5 (esp_wifi.h, esp_wifi_set_channel): in softAP mode with associated stations the call starts the
// CSA process - the AP adds a CSA element to csa_count beacons, then moves and posts
// WIFI_EVENT_HOME_CHANNEL_CHANGE. With no stations there is nobody to announce to and the AP just moves.
// In STA+softAP mode IDF forbids the call while stations are associated, so that case is refused.
namespace softapchan {

enum class Phase : uint8_t { IDLE, SWITCHING, DONE, FAILED };

struct Info {  // read from the driver
  bool running;      // Wi-Fi mode includes the AP interface
  uint8_t channel;   // home channel the driver reports, 0 = unreadable
  apchannel::Range range;
  char country[3];
  uint8_t csaCount;  // beacons that carry the announcement
  uint16_t beaconTu;
  int clients;
};

struct Status {
  Phase phase;
  uint8_t from, target;
  int clientsAtStart;   // > 0: the move was announced with CSA
  uint32_t elapsedMs;   // switch start to verified home channel (or failure)
  bool eventSeen;       // driver posted WIFI_EVENT_HOME_CHANNEL_CHANGE to the target
  uint32_t disconnects; // stations the AP dropped since the switch began
  char message[64];
};

constexpr uint8_t CSA_BEACONS = 5;

// After WiFi.softAP(): Arduino zeroes csa_count, so set it, pin HT20 (a 20 MHz AP may move to any allowed
// channel) and listen for the driver's channel and disconnect events.
void attach(uint8_t csaCount = CSA_BEACONS);
void detach();
// Channel to start the hotspot on: the last verified switch target if the region still allows it.
uint8_t startChannel(uint8_t fallback);

Info info();
// Starts a switch. False when refused or the driver returned an error; status().message says why.
bool begin(uint8_t target);
// Drives SWITCHING to DONE (home channel read back equals the target) or FAILED (timeout). Call from loop.
void poll();
Status status();

}  // namespace softapchan
