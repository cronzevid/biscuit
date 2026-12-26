#include "BleAnalyzerActivity.h"

#include <BLEDevice.h>
#include <GfxRenderer.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/DeviceSignatures.h"
#include "util/RadioManager.h"

namespace {

BleAnalyzerActivity* active = nullptr;
constexpr uint32_t PRESENT_MS = 60000;  // a device counts as around for a minute after its last advert

const char* const CATEGORY_NAMES[] = {"Apple",     "Microsoft", "Samsung", "Google",    "Trackers", "Flipper",
                                      "Meta glasses", "Flock",  "iBeacon", "Eddystone", "Other"};

class BleCallback final : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice device) override {
    if (!active) return;
    const uint8_t* payload = device.getPayload();
    const size_t length = device.getPayloadLength();
    marauder::IBeaconPayload beacon;
    const bool isBeacon = marauder::parseIBeacon(payload, length, beacon);
    BLEAddress address = device.getAddress();
    const auto category =
        isBeacon ? BleAnalyzerActivity::IBEACON : BleAnalyzerActivity::classify(payload, length, device.getName().c_str());
    active->advert(address.getNative(), category, static_cast<int8_t>(device.getRSSI()), isBeacon ? &beacon : nullptr);
  }
};
BleCallback bleCallback;

}  // namespace

BleAnalyzerActivity::Category BleAnalyzerActivity::classify(const uint8_t* payload, const size_t length,
                                                            const char* name) {
  if (signatures::isFlipper(payload, length)) return FLIPPER;
  if (signatures::isMetaGlasses(payload, length)) return META;
  if (signatures::isFlock(payload, length, name)) return FLOCK;
  Category result = OTHER;
  signatures::forEachAd(payload, length, [&](const uint8_t type, const uint8_t* data, const size_t len) {
    if (result != OTHER) return;
    if (type == 0xFF && len >= 2) {
      const uint16_t company = data[0] | (data[1] << 8);
      if (company == 0x004C) result = (len >= 3 && data[2] == 0x12) ? TRACKER : APPLE;  // 0x12: Find My
      else if (company == 0x0006) result = MICROSOFT;
      else if (company == 0x0075) result = SAMSUNG;
      else if (company == 0x00E0) result = GOOGLE;
    } else if ((type == 0x02 || type == 0x03 || type == 0x16) && len >= 2) {
      const uint16_t uuid = data[0] | (data[1] << 8);
      if (uuid == 0xFEAA) result = EDDYSTONE;
      else if (uuid == 0xFE2C) result = GOOGLE;                                    // Fast Pair
      else if (uuid == 0xFEED || uuid == 0xFD5A || uuid == 0xFD44) result = TRACKER;  // Tile, SmartTag, Find My
    }
  });
  return result;
}

void BleAnalyzerActivity::advert(const uint8_t* mac, const Category category, const int8_t rssi,
                                 const marauder::IBeaconPayload* beacon) {
  const uint32_t now = millis();
  portENTER_CRITICAL(&mux);
  adverts = adverts + 1;
  int slot = -1;
  for (int i = 0; i < deviceCount; i++) {
    if (memcmp(devices[i].mac, mac, 6) == 0) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    if (deviceCount < MAX_DEVICES) {
      slot = deviceCount++;
    } else {
      slot = 0;
      for (int i = 1; i < deviceCount; i++) {
        if (devices[i].lastSeenMs < devices[slot].lastSeenMs) slot = i;
      }
    }
    memcpy(devices[slot].mac, mac, 6);
  }
  devices[slot].category = category;
  devices[slot].rssi = rssi;
  devices[slot].lastSeenMs = now;
  if (beacon) {
    int b = -1;
    for (int i = 0; i < beaconCount; i++) {
      if (marauder::sameIBeacon(beacons[i].payload, *beacon)) b = i;
    }
    if (b < 0 && beaconCount < MAX_BEACONS) b = beaconCount++;
    if (b >= 0) {
      beacons[b].payload = *beacon;
      beacons[b].rssi = rssi;
      beacons[b].lastSeenMs = now;
    }
  }
  portEXIT_CRITICAL(&mux);
}

void BleAnalyzerActivity::onEnter() {
  Activity::onEnter();
  deviceCount = 0;
  beaconCount = 0;
  adverts = 0;
  lastAdverts = 0;
  historyCount = 0;
  view = OVERVIEW;
  active = this;
  if (RADIO.ensureBle()) {
    BLEScan* scan = BLEDevice::getScan();
    scan->setAdvertisedDeviceCallbacks(&bleCallback, /*wantDuplicates=*/true);
    scan->setActiveScan(false);
    scan->setInterval(100);
    scan->setWindow(99);
    scan->clearResults();
    scan->start(0, nullptr, true);
    radioUp = true;
  }
  lastSampleMs = lastRestartMs = millis();
  requestUpdate();
}

void BleAnalyzerActivity::onExit() {
  if (radioUp) {
    BLEDevice::getScan()->stop();
    BLEDevice::getScan()->clearResults();
    RADIO.shutdown();
    radioUp = false;
  }
  active = nullptr;
  Activity::onExit();
}

void BleAnalyzerActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    finish();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    view = view == OVERVIEW ? BEACONS : OVERVIEW;
    requestUpdate();
  }
  const unsigned long now = millis();
  // The library also keeps every result in a map; clear it now and then so it cannot grow.
  if (radioUp && now - lastRestartMs >= 30000) {
    lastRestartMs = now;
    BLEScan* scan = BLEDevice::getScan();
    scan->stop();
    scan->clearResults();
    scan->start(0, nullptr, true);
  }
  if (now - lastSampleMs >= 2000) {
    const uint32_t total = adverts;
    const uint16_t rate = static_cast<uint16_t>((total - lastAdverts) * 1000 / (now - lastSampleMs));
    lastAdverts = total;
    lastSampleMs = now;
    RenderLock lock;
    if (historyCount < HISTORY) {
      rateHistory[historyCount++] = rate;
    } else {
      memmove(rateHistory, rateHistory + 1, sizeof(uint16_t) * (HISTORY - 1));
      rateHistory[HISTORY - 1] = rate;
    }
    requestUpdate();
  }
}

void BleAnalyzerActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                 view == OVERVIEW ? "BLE Analyzer" : "iBeacons");
  if (view == OVERVIEW) {
    renderOverview();
  } else {
    renderBeacons();
  }
  const auto labels = mappedInput.mapLabels("Back", view == OVERVIEW ? "iBeacons" : "Overview", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}

void BleAnalyzerActivity::renderOverview() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int w = renderer.getScreenWidth();
  const uint32_t now = millis();
  int counts[CATEGORY_COUNT] = {};
  int total = 0;
  int strong = 0;
  portENTER_CRITICAL(&mux);
  for (int i = 0; i < deviceCount; i++) {
    if (now - devices[i].lastSeenMs > PRESENT_MS) continue;
    counts[devices[i].category]++;
    total++;
    strong += devices[i].rssi > -60;  // roughly within a few metres
  }
  portEXIT_CRITICAL(&mux);

  int y = metrics.topPadding + metrics.headerHeight + 8;
  char buf[64];
  const uint16_t rate = historyCount ? rateHistory[historyCount - 1] : 0;
  snprintf(buf, sizeof(buf), "%d devices (last minute)  |  %d close  |  %u adverts/s", total, strong, rate);
  renderer.drawText(SMALL_FONT_ID, 8, y, buf);
  y += renderer.getLineHeight(SMALL_FONT_ID) + 10;

  // One bar per category, scaled to the largest.
  const int maxCount = std::max(1, *std::max_element(counts, counts + CATEGORY_COUNT));
  const int labelW = 120;
  const int rowH = renderer.getLineHeight(UI_10_FONT_ID) + 6;
  for (int c = 0; c < CATEGORY_COUNT; c++) {
    renderer.drawText(UI_10_FONT_ID, 8, y, CATEGORY_NAMES[c]);
    const int barMax = w - labelW - 50;
    const int bw = counts[c] * barMax / maxCount;
    if (bw > 0) renderer.fillRect(labelW, y + 3, bw, rowH - 10, true);
    snprintf(buf, sizeof(buf), "%d", counts[c]);
    renderer.drawText(UI_10_FONT_ID, labelW + bw + 6, y, buf);
    y += rowH;
  }
  y += 8;

  // Advert rate over the last two minutes.
  const int graphH = 120;
  renderer.drawText(SMALL_FONT_ID, 8, y, "Adverts per second, last 2 minutes");
  y += renderer.getLineHeight(SMALL_FONT_ID) + 4;
  renderer.drawRect(0, y, w, graphH + 1);
  const uint16_t peak = std::max<uint16_t>(1, *std::max_element(rateHistory, rateHistory + std::max(1, historyCount)));
  const int step = std::max(1, w / HISTORY);
  for (int i = 0; i < historyCount; i++) {
    const int h = rateHistory[i] * graphH / peak;
    const int x = w - (historyCount - i) * step;
    if (h > 0 && x >= 0) renderer.fillRect(x, y + graphH - h, std::max(1, step - 1), h, true);
  }
}

void BleAnalyzerActivity::renderBeacons() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  int y = metrics.topPadding + metrics.headerHeight + 8;
  const uint32_t now = millis();
  Beacon copy[MAX_BEACONS];
  portENTER_CRITICAL(&mux);
  const int n = beaconCount;
  memcpy(copy, beacons, sizeof(Beacon) * n);
  portEXIT_CRITICAL(&mux);
  if (n == 0) {
    renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2, "No iBeacons heard yet");
    return;
  }
  char buf[64];
  for (int i = 0; i < n; i++) {
    const uint8_t* u = copy[i].payload.uuid;
    snprintf(buf, sizeof(buf), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", u[0], u[1],
             u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
    renderer.drawText(SMALL_FONT_ID, 8, y, buf, true, EpdFontFamily::BOLD);
    y += renderer.getLineHeight(SMALL_FONT_ID) + 2;
    // Distance estimate from the calibrated 1 m power: rough, walls and bodies change it.
    const int8_t power = copy[i].payload.measured_power;
    const float metres = power ? powf(10.0f, (power - copy[i].rssi) / 20.0f) : 0.0f;
    snprintf(buf, sizeof(buf), "major %u  minor %u  %d dBm  ~%.1f m  %lus ago", copy[i].payload.major,
             copy[i].payload.minor, copy[i].rssi, metres, static_cast<unsigned long>((now - copy[i].lastSeenMs) / 1000));
    renderer.drawText(SMALL_FONT_ID, 8, y, buf);
    y += renderer.getLineHeight(SMALL_FONT_ID) + 10;
  }
}
