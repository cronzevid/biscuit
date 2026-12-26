#include "RemoteIdActivity.h"

#include <BLEDevice.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <RemoteIdDecoder.h>
#include <RemoteIdMerge.h>
#include <WiFi.h>
#include <esp_wifi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/RadioManager.h"

namespace {

// Wi-Fi gets most of the time: NAN and beacon Remote ID sit on channel 6 (ASTM's preferred NAN
// channel) three dwells in four; the fourth walks channels 1..13 for beacons elsewhere.
constexpr unsigned long WIFI_PHASE_MS = 8000;
constexpr unsigned long BLE_PHASE_MS = 5000;
constexpr unsigned long HOP_MS = 400;
constexpr uint32_t LOST_AFTER_MS = 10000;
constexpr uint32_t FORGET_AFTER_MS = 5UL * 60UL * 1000UL;
constexpr const char* LOG_PATH = "/biscuit/logs/remoteid.csv";

RemoteIdActivity* active = nullptr;
const RemoteIdDecoder decoder;

void wifiCallback(void* buf, wifi_promiscuous_pkt_type_t type) {
  if (!active || type != WIFI_PKT_MGMT || !buf) return;
  const auto* packet = static_cast<const wifi_promiscuous_pkt_t*>(buf);
  size_t length = packet->rx_ctrl.sig_len;
  if (length >= 4) length -= 4;  // FCS
  const uint8_t* frame = packet->payload;
  if (length < 24 || (frame[0] != 0x80 && frame[0] != 0xD0)) return;  // beacon or action (NAN)
  RemoteIdRecord decoded;
  RemoteIdTransport transport = RemoteIdTransport::WifiBeacon;
  RemoteIdDecodeResult result = decoder.decodeWifiBeacon(frame, length, decoded);
  if (result != RemoteIdDecodeResult::Decoded) {
    result = decoder.decodeWifiNan(frame, length, decoded);
    transport = RemoteIdTransport::WifiNan;
  }
  if (result != RemoteIdDecodeResult::Decoded) return;
  active->ingest(decoded, frame + 10, transport, packet->rx_ctrl.rssi, packet->rx_ctrl.channel);
}

class BleCallback final : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice device) override {
    if (!active) return;
    const uint8_t* payload = device.getPayload();
    const size_t length = device.getPayloadLength();
    // Walk the AD structures for Service Data - 16-bit UUID (0x16) carrying 0xFFFA.
    for (size_t offset = 0; payload && offset + 1 < length;) {
      const size_t adLength = payload[offset];
      if (adLength == 0 || offset + adLength + 1 > length) break;
      if (payload[offset + 1] == 0x16 && adLength >= 4) {
        RemoteIdRecord decoded;
        if (decoder.decodeBleServiceData(payload + offset + 2, adLength - 1, decoded) ==
            RemoteIdDecodeResult::Decoded) {
          uint8_t mac[6];
          BLEAddress address = device.getAddress();
          memcpy(mac, address.getNative(), 6);
          active->ingest(decoded, mac, RemoteIdTransport::BleLegacy, static_cast<int8_t>(device.getRSSI()), 0);
          return;
        }
      }
      offset += adLength + 1;
    }
  }
};
BleCallback bleCallback;

const char* uaTypeName(const uint8_t type) {
  static const char* const NAMES[] = {"none",           "aeroplane",       "multirotor/heli", "gyroplane",
                                      "hybrid lift",    "ornithopter",     "glider",          "kite",
                                      "free balloon",   "captive balloon", "airship",         "parachute",
                                      "rocket",         "tethered",        "ground obstacle", "other"};
  return type < 16 ? NAMES[type] : "?";
}

const char* statusName(const uint8_t status) {
  static const char* const NAMES[] = {"undeclared", "on ground", "airborne", "EMERGENCY", "SYSTEM FAILURE"};
  return status < 5 ? NAMES[status] : "?";
}

void recordTitle(const RemoteIdRecord& r, char* out, const size_t size) {
  if (r.hasUasId && r.uasId[0]) {
    snprintf(out, size, "%s", r.uasId);
  } else if (r.hasDescription && r.description[0]) {
    snprintf(out, size, "%s", r.description);
  } else {
    snprintf(out, size, "%02X:%02X:%02X:%02X:%02X:%02X", r.mac[0], r.mac[1], r.mac[2], r.mac[3], r.mac[4],
             r.mac[5]);
  }
}

}  // namespace

void RemoteIdActivity::ingest(const RemoteIdRecord& decoded, const uint8_t mac[6], const RemoteIdTransport transport,
                              const int8_t rssi, const uint8_t wifiChannel) {
  const uint32_t now = millis();
  portENTER_CRITICAL(&storeMux);
  // Same identity rules as Marauder: a UAS ID wins over a MAC-only provisional record.
  RemoteIdRecord* record = decoded.hasUasId ? store.findByUasId(decoded.uasId) : nullptr;
  RemoteIdRecord* provisional = store.findByMac(mac);
  if (record == nullptr) {
    record = &store.observe(mac, transport, rssi, now);
  } else {
    if (provisional != nullptr && provisional != record) {
      remoteIdMergeRecord(*record, *provisional);
      record->transportMask |= provisional->transportMask;
      record->packetCount += provisional->packetCount;
      record->lostCount += provisional->lostCount;
      record->reacquiredCount += provisional->reacquiredCount;
      store.eraseByMac(mac, record);
      record = store.findByUasId(decoded.uasId);
    }
    if (record) remoteIdUpdateObservation(*record, mac, transport, rssi, now);
  }
  if (record) {
    remoteIdMergeRecord(*record, decoded);
    if (wifiChannel) record->lastWifiChannel = wifiChannel;
  }
  portEXIT_CRITICAL(&storeMux);
  dirty = true;
}

size_t RemoteIdActivity::snapshot(RemoteIdRecord* out, const size_t capacity) {
  portENTER_CRITICAL(&storeMux);
  const size_t n = std::min(store.size(), capacity);
  for (size_t i = 0; i < n; i++) out[i] = *store.at(i);
  portEXIT_CRITICAL(&storeMux);
  return n;
}

void RemoteIdActivity::onEnter() {
  Activity::onEnter();
  store.clear();
  view = LIST;
  selected = 0;
  active = this;
  startWifi();
  requestUpdate();
}

void RemoteIdActivity::onExit() {
  stopRadio();
  active = nullptr;
  Activity::onExit();
}

void RemoteIdActivity::startWifi() {
  if (radioUp && phase == BLE) {
    BLEDevice::getScan()->stop();
    BLEDevice::getScan()->clearResults();
  }
  if (!RADIO.ensureWifi()) return;
  WiFi.disconnect();
  wifi_promiscuous_filter_t filter = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT};
  esp_wifi_set_promiscuous_filter(&filter);
  esp_wifi_set_promiscuous_rx_cb(wifiCallback);
  esp_wifi_set_promiscuous(true);
  channel = 6;
  esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  phase = WIFI;
  radioUp = true;
  phaseStartMs = lastHopMs = millis();
}

void RemoteIdActivity::startBle() {
  esp_wifi_set_promiscuous(false);
  if (!RADIO.ensureBle()) return;
  BLEScan* scan = BLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(&bleCallback, /*wantDuplicates=*/true);
  scan->setActiveScan(false);  // Remote ID is all in the advert; no scan requests needed
  scan->setInterval(100);
  scan->setWindow(99);
  scan->clearResults();
  scan->start(0, nullptr, true);
  phase = BLE;
  radioUp = true;
  phaseStartMs = millis();
}

void RemoteIdActivity::stopRadio() {
  if (!radioUp) return;
  if (phase == WIFI) {
    esp_wifi_set_promiscuous(false);
  } else {
    BLEDevice::getScan()->stop();
    BLEDevice::getScan()->clearResults();
  }
  RADIO.shutdown();
  radioUp = false;
}

void RemoteIdActivity::hop() {
  const uint8_t step = hopStep++ & 3;
  if (step == 3) {
    beaconChannel = beaconChannel >= 13 ? 1 : beaconChannel + 1;
    channel = beaconChannel;
  } else {
    channel = 6;
  }
  esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
}

void RemoteIdActivity::logUpdated(const unsigned long now) {
  RemoteIdRecord copy[CAPACITY];
  const size_t n = snapshot(copy, CAPACITY);
  bool any = false;
  for (size_t i = 0; i < n; i++) any |= copy[i].lastSeenMs > lastLogMs;
  if (!any) {
    lastLogMs = now;
    return;
  }
  Storage.mkdir("/biscuit/logs");
  const bool fresh = !Storage.exists(LOG_PATH);
  HalFile file = Storage.open(LOG_PATH, O_WRITE | O_CREAT | O_APPEND);
  if (!file) return;
  if (fresh) {
    file.print("uptime_s,uas_id,operator_id,description,ua_type,status,lat,lon,alt_geo_m,height_m,speed_mps,"
               "heading_deg,operator_lat,operator_lon,rssi,transports\n");
  }
  char line[256];
  char transports[16];
  for (size_t i = 0; i < n; i++) {
    const RemoteIdRecord& r = copy[i];
    if (r.lastSeenMs <= lastLogMs) continue;
    remoteIdFormatTransports(r.transportMask, transports, sizeof(transports));
    snprintf(line, sizeof(line), "%lu,%s,%s,%s,%s,%s,%.7f,%.7f,%.1f,%.1f,%.1f,%u,%.7f,%.7f,%d,%s\n", now / 1000,
             r.uasId, r.operatorId, r.description, uaTypeName(r.uaType), statusName(r.operationalStatus),
             r.latitudeE7 / 1e7, r.longitudeE7 / 1e7, r.altitudeGeoM, r.heightM, r.horizontalSpeedMps,
             static_cast<unsigned>(r.directionDeg), r.operatorLatitudeE7 / 1e7, r.operatorLongitudeE7 / 1e7, r.rssi,
             transports);
    file.print(line);
  }
  file.close();
  lastLogMs = now;
}

void RemoteIdActivity::loop() {
  const unsigned long now = millis();

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    if (view == DETAIL) {
      view = LIST;
      requestUpdate();
    } else {
      finish();
    }
    return;
  }
  const int count = static_cast<int>(store.size());
  if (view == LIST) {
    buttonNavigator.onNext([this, count] {
      if (count > 0) selected = ButtonNavigator::nextIndex(selected, count);
      requestUpdate();
    });
    buttonNavigator.onPrevious([this, count] {
      if (count > 0) selected = ButtonNavigator::previousIndex(selected, count);
      requestUpdate();
    });
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) && count > 0) {
      view = DETAIL;
      requestUpdate();
    }
  }

  // Radio schedule.
  if (phase == WIFI) {
    if (now - lastHopMs >= HOP_MS) {
      lastHopMs = now;
      hop();
    }
    if (now - phaseStartMs >= WIFI_PHASE_MS) startBle();
  } else if (now - phaseStartMs >= BLE_PHASE_MS) {
    startWifi();
  }

  if (now - lastHousekeepingMs >= 1000) {
    lastHousekeepingMs = now;
    portENTER_CRITICAL(&storeMux);
    store.updateLifecycle(now, LOST_AFTER_MS);
    store.pruneStale(now, FORGET_AFTER_MS);
    portEXIT_CRITICAL(&storeMux);
    if (now - lastLogMs >= 5000) logUpdated(now);
    if (dirty || view == DETAIL) {  // ages and the lost state change every second
      dirty = false;
      requestUpdate();
    }
  }
}

void RemoteIdActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                 "Drone Remote ID");
  if (view == DETAIL) {
    renderDetail();
  } else {
    renderList();
  }
  renderer.displayBuffer();
}

void RemoteIdActivity::renderList() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  int y = metrics.topPadding + metrics.headerHeight + 4;

  RemoteIdRecord* copy = shown;
  const size_t n = snapshot(copy, CAPACITY);
  if (selected >= static_cast<int>(n)) selected = n ? static_cast<int>(n) - 1 : 0;

  char status[64];
  if (phase == WIFI) {
    snprintf(status, sizeof(status), "Listening: Wi-Fi ch%u  |  %u aircraft", channel, static_cast<unsigned>(n));
  } else {
    snprintf(status, sizeof(status), "Listening: Bluetooth  |  %u aircraft", static_cast<unsigned>(n));
  }
  renderer.drawText(SMALL_FONT_ID, 8, y, status);
  y += renderer.getLineHeight(SMALL_FONT_ID) + 6;

  if (n == 0) {
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2 - 30, "No drones heard yet");
    renderer.drawCenteredText(SMALL_FONT_ID, pageHeight / 2, "Remote ID: Wi-Fi beacon/NAN + BLE, ~0.5-2 km");
  } else {
    const uint32_t now = millis();
    GUI.drawList(
        renderer, Rect{0, y, pageWidth, pageHeight - y - metrics.buttonHintsHeight}, static_cast<int>(n), selected,
        [copy](int i) -> std::string {
          char title[32];
          recordTitle(copy[i], title, sizeof(title));
          return std::string(copy[i].isLost ? "(lost) " : "") + title;
        },
        [copy, now](int i) -> std::string {
          const RemoteIdRecord& r = copy[i];
          char line[96];
          char transports[16];
          remoteIdFormatTransports(r.transportMask, transports, sizeof(transports));
          int used = 0;
          if (r.hasLocation && r.heightValid) {
            used += snprintf(line + used, sizeof(line) - used, "%.0fm ", r.heightM);
          } else if (r.hasLocation && r.altitudeGeoValid) {
            used += snprintf(line + used, sizeof(line) - used, "alt %.0fm ", r.altitudeGeoM);
          }
          if (r.horizontalSpeedValid) used += snprintf(line + used, sizeof(line) - used, "%.1fm/s ", r.horizontalSpeedMps);
          if (r.hasLocation && r.hasOperatorLocation &&
              remoteIdCoordinatesValid(r.operatorLatitudeE7, r.operatorLongitudeE7)) {
            used += snprintf(line + used, sizeof(line) - used, "op %.0fm ",
                             remoteIdDistanceMeters(r.latitudeE7, r.longitudeE7, r.operatorLatitudeE7,
                                                    r.operatorLongitudeE7));
          }
          snprintf(line + used, sizeof(line) - used, "%s %ddBm %lus", transports, r.rssi,
                   static_cast<unsigned long>((now - r.lastSeenMs) / 1000));
          return line;
        });
  }

  const auto labels = mappedInput.mapLabels("Back", n ? "Details" : "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  GUI.drawSideButtonHints(renderer, "^", "v");
}

void RemoteIdActivity::renderDetail() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  RemoteIdRecord* copy = shown;
  const size_t n = snapshot(copy, CAPACITY);
  if (selected >= static_cast<int>(n)) {
    renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2, "Aircraft forgotten");
    return;
  }
  const RemoteIdRecord& r = copy[selected];
  const uint32_t now = millis();
  int y = metrics.topPadding + metrics.headerHeight + 8;
  const int lh = renderer.getLineHeight(UI_10_FONT_ID) + 4;
  char buf[96];
  const auto line = [&](const char* text, const bool bold = false) {
    renderer.drawText(UI_10_FONT_ID, 12, y, text, true, bold ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    y += lh;
  };

  recordTitle(r, buf, sizeof(buf));
  line(buf, true);
  if (r.hasOperatorId) {
    snprintf(buf, sizeof(buf), "Operator: %s", r.operatorId);
    line(buf);
  }
  if (r.hasDescription) {
    snprintf(buf, sizeof(buf), "Info: %s", r.description);
    line(buf);
  }
  snprintf(buf, sizeof(buf), "Type: %s  |  %s", uaTypeName(r.uaType), statusName(r.operationalStatus));
  line(buf);
  if (r.hasLocation && remoteIdCoordinatesValid(r.latitudeE7, r.longitudeE7)) {
    snprintf(buf, sizeof(buf), "Drone: %.6f, %.6f", r.latitudeE7 / 1e7, r.longitudeE7 / 1e7);
    line(buf);
    int used = snprintf(buf, sizeof(buf), "Alt:");
    if (r.altitudeGeoValid) used += snprintf(buf + used, sizeof(buf) - used, " %.0fm geo", r.altitudeGeoM);
    if (r.heightValid)
      used += snprintf(buf + used, sizeof(buf) - used, "  %.0fm %s", r.heightM,
                       r.heightIsAboveGround ? "AGL" : "over takeoff");
    line(buf);
    used = snprintf(buf, sizeof(buf), "Move:");
    if (r.horizontalSpeedValid) used += snprintf(buf + used, sizeof(buf) - used, " %.1f m/s", r.horizontalSpeedMps);
    if (r.verticalSpeedValid) used += snprintf(buf + used, sizeof(buf) - used, "  vert %+.1f", r.verticalSpeedMps);
    if (r.directionValid) used += snprintf(buf + used, sizeof(buf) - used, "  heading %u", r.directionDeg);
    line(buf);
  } else {
    line("Drone position: not broadcast yet");
  }
  if (r.hasOperatorLocation && remoteIdCoordinatesValid(r.operatorLatitudeE7, r.operatorLongitudeE7)) {
    snprintf(buf, sizeof(buf), "Pilot: %.6f, %.6f", r.operatorLatitudeE7 / 1e7, r.operatorLongitudeE7 / 1e7);
    line(buf);
    if (r.hasLocation) {
      const float d = remoteIdDistanceMeters(r.operatorLatitudeE7, r.operatorLongitudeE7, r.latitudeE7, r.longitudeE7);
      const float b = remoteIdBearingDegrees(r.operatorLatitudeE7, r.operatorLongitudeE7, r.latitudeE7, r.longitudeE7);
      snprintf(buf, sizeof(buf), "Drone is %.0f m from pilot, bearing %.0f", d, b);
      line(buf);
    }
  }
  char transports[16];
  remoteIdFormatTransports(r.transportMask, transports, sizeof(transports));
  snprintf(buf, sizeof(buf), "Signal: %d dBm  %s  ch%u", r.rssi, transports, r.lastWifiChannel);
  line(buf);
  snprintf(buf, sizeof(buf), "Packets: %lu (%.1f/s)  seen %lus ago%s", static_cast<unsigned long>(r.packetCount),
           r.packetRateHz, static_cast<unsigned long>((now - r.lastSeenMs) / 1000), r.isLost ? "  LOST" : "");
  line(buf);
  if (r.hasAuthentication) line("Authentication message present");
  y += 6;
  renderer.drawText(SMALL_FONT_ID, 12, y, "Logged to /biscuit/logs/remoteid.csv");

  const auto labels = mappedInput.mapLabels("Back", "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}
