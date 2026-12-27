#include "SoftApChannel.h"

#include <Arduino.h>
#include <HalStorage.h>
#include <Logging.h>
#include <WiFi.h>
#include <esp_event.h>
#include <esp_wifi.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>

namespace softapchan {

namespace {

constexpr char SAVED_CHANNEL[] = "/biscuit/hotspot.dat";  // one byte: last verified switch target

std::atomic<uint8_t> homeChannelEvent{0};
std::atomic<uint32_t> disconnectEvents{0};
esp_event_handler_instance_t homeHandler = nullptr;
esp_event_handler_instance_t disconnectHandler = nullptr;

Status current{};
uint32_t startMs = 0;
uint32_t timeoutMs = 0;

void onHomeChannel(void*, esp_event_base_t, int32_t, void* data) {
  homeChannelEvent.store(static_cast<const wifi_event_home_channel_change_t*>(data)->new_chan);
}

void onDisconnect(void*, esp_event_base_t, int32_t, void*) { disconnectEvents.fetch_add(1); }

void saveChannel(const uint8_t ch) {
  Storage.mkdir("/biscuit");
  HalFile f;
  if (Storage.openFileForWrite("APCH", SAVED_CHANNEL, f)) {
    f.write(&ch, 1);
    f.close();
  }
}

bool refuse(const Phase phase, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
bool refuse(const Phase phase, const char* fmt, ...) {
  current.phase = phase;
  va_list args;
  va_start(args, fmt);
  vsnprintf(current.message, sizeof(current.message), fmt, args);
  va_end(args);
  LOG_INF("APCH", "%s", current.message);
  return false;
}

}  // namespace

void attach(const uint8_t csaCount) {
  current = Status{};
  wifi_config_t cfg{};
  if (esp_wifi_get_config(WIFI_IF_AP, &cfg) == ESP_OK && cfg.ap.csa_count != csaCount) {
    cfg.ap.csa_count = csaCount;  // called right after softAP start, before any station can associate
    const esp_err_t err = esp_wifi_set_config(WIFI_IF_AP, &cfg);
    if (err != ESP_OK) LOG_ERR("APCH", "csa_count: %s", esp_err_to_name(err));
  }
  const esp_err_t bw = esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW_HT20);
  if (bw != ESP_OK) LOG_ERR("APCH", "HT20: %s", esp_err_to_name(bw));
  if (!homeHandler) {
    esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_HOME_CHANNEL_CHANGE, onHomeChannel, nullptr,
                                        &homeHandler);
  }
  if (!disconnectHandler) {
    esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_AP_STADISCONNECTED, onDisconnect, nullptr,
                                        &disconnectHandler);
  }
}

void detach() {
  if (homeHandler) esp_event_handler_instance_unregister(WIFI_EVENT, WIFI_EVENT_HOME_CHANNEL_CHANGE, homeHandler);
  if (disconnectHandler) {
    esp_event_handler_instance_unregister(WIFI_EVENT, WIFI_EVENT_AP_STADISCONNECTED, disconnectHandler);
  }
  homeHandler = nullptr;
  disconnectHandler = nullptr;
  current = Status{};
}

uint8_t startChannel(const uint8_t fallback) {
  uint8_t ch = 0;
  HalFile f;
  if (Storage.openFileForRead("APCH", SAVED_CHANNEL, f)) {
    if (f.read(&ch, 1) != 1) ch = 0;
    f.close();
  }
  wifi_country_t country{};
  if (esp_wifi_get_country(&country) != ESP_OK) return fallback;
  return apchannel::allowed(apchannel::rangeFor(country.schan, country.nchan), ch) && ch != 14 ? ch : fallback;
}

Info info() {
  Info i{};
  wifi_mode_t mode = WIFI_MODE_NULL;
  i.running = esp_wifi_get_mode(&mode) == ESP_OK && (mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA);
  i.range = {1, 11};
  wifi_country_t country{};
  if (esp_wifi_get_country(&country) == ESP_OK) {
    i.range = apchannel::rangeFor(country.schan, country.nchan);
    i.country[0] = country.cc[0];
    i.country[1] = country.cc[1];
  }
  if (!i.running) return i;
  wifi_config_t cfg{};
  if (esp_wifi_get_config(WIFI_IF_AP, &cfg) == ESP_OK) {
    i.csaCount = cfg.ap.csa_count;
    i.beaconTu = cfg.ap.beacon_interval;
  }
  wifi_second_chan_t second;
  if (esp_wifi_get_home_channel(&i.channel, &second) != ESP_OK) i.channel = 0;
  wifi_sta_list_t list{};
  i.clients = esp_wifi_ap_get_sta_list(&list) == ESP_OK ? list.num : 0;
  return i;
}

bool begin(const uint8_t target) {
  if (current.phase == Phase::SWITCHING) return false;  // keep the running switch's status
  current = Status{};
  disconnectEvents.store(0);
  wifi_mode_t mode = WIFI_MODE_NULL;
  if (esp_wifi_get_mode(&mode) != ESP_OK || (mode != WIFI_MODE_AP && mode != WIFI_MODE_APSTA)) {
    return refuse(Phase::FAILED, "Hotspot is not running");
  }
  const Info i = info();
  if (!apchannel::allowed(i.range, target)) {
    return refuse(Phase::FAILED, "Ch %u not allowed in region %s (%u-%u)", target, i.country, i.range.first,
                  i.range.last);
  }
  if (target == 14) return refuse(Phase::FAILED, "Ch 14 is 802.11b only; the hotspot runs 11n");
  if (i.channel == 0) return refuse(Phase::FAILED, "Driver did not report the current channel");
  if (target == i.channel) return refuse(Phase::IDLE, "Already on ch %u", target);
  if (mode == WIFI_MODE_APSTA) {
    // The STA side shares the radio: moving would pull it off its network, and IDF has no CSA in this mode.
    if (WiFi.status() == WL_CONNECTED || WiFi.scanComplete() == WIFI_SCAN_RUNNING) {
      return refuse(Phase::FAILED, "Station interface is using the radio");
    }
    if (i.clients) return refuse(Phase::FAILED, "No CSA in STA+AP mode with clients");
  }

  homeChannelEvent.store(0);
  const esp_err_t err = esp_wifi_set_channel(target, WIFI_SECOND_CHAN_NONE);
  LOG_INF("APCH", "ch %u -> %u, %d client(s), csa_count %u: %s", i.channel, target, i.clients, i.csaCount,
          esp_err_to_name(err));
  if (err != ESP_OK) return refuse(Phase::FAILED, "Driver refused: %s", esp_err_to_name(err));

  current = Status{};
  current.phase = Phase::SWITCHING;
  current.from = i.channel;
  current.target = target;
  current.clientsAtStart = i.clients;
  startMs = millis();
  timeoutMs = apchannel::switchTimeoutMs(i.csaCount, i.beaconTu);
  if (i.clients) {
    snprintf(current.message, sizeof(current.message), "Announcing (CSA) to %d client(s), %u beacons...",
             i.clients, i.csaCount);
  } else {
    snprintf(current.message, sizeof(current.message), "No clients to announce to: moving...");
  }
  return true;
}

void poll() {
  if (current.phase != Phase::SWITCHING) return;
  uint8_t ch = 0;
  wifi_second_chan_t second;
  if (esp_wifi_get_home_channel(&ch, &second) != ESP_OK) ch = 0;
  current.eventSeen = homeChannelEvent.load() == current.target;
  current.elapsedMs = millis() - startMs;
  // With clients the move happens only at the end of the countdown, which the driver signals with the event.
  if (ch == current.target && (current.eventSeen || current.clientsAtStart == 0)) {
    current.phase = Phase::DONE;
    if (current.clientsAtStart) {
      snprintf(current.message, sizeof(current.message), "On ch %u after %lu ms, CSA sent to %d client(s)", ch,
               static_cast<unsigned long>(current.elapsedMs), current.clientsAtStart);
    } else {
      snprintf(current.message, sizeof(current.message), "On ch %u after %lu ms (no clients, no CSA)", ch,
               static_cast<unsigned long>(current.elapsedMs));
    }
    LOG_INF("APCH", "%s", current.message);
    saveChannel(ch);
  } else if (current.elapsedMs > timeoutMs) {
    refuse(Phase::FAILED, "Timeout: radio reads ch %u, %s", ch, current.eventSeen ? "event seen" : "no switch event");
  }
}

Status status() {
  Status s = current;
  s.disconnects = s.phase == Phase::IDLE ? 0 : disconnectEvents.load();
  return s;
}

}  // namespace softapchan
