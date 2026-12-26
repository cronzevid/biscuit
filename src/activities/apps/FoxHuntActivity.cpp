#include "FoxHuntActivity.h"

#include <BLEDevice.h>
#include <GfxRenderer.h>
#include <WiFi.h>
#include <esp_wifi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/RadioManager.h"
#include "util/TargetDB.h"

namespace {

FoxHuntActivity* active = nullptr;
constexpr unsigned long HOP_MS = 250;
constexpr unsigned long SAMPLE_MS = 1000;

void wifiCallback(void* buf, wifi_promiscuous_pkt_type_t type) {
  if (!active || !buf || type == WIFI_PKT_CTRL) return;
  const auto* pkt = static_cast<const wifi_promiscuous_pkt_t*>(buf);
  if (pkt->rx_ctrl.sig_len < 24) return;
  // Address 2 is the transmitter in management and data frames.
  if (memcmp(pkt->payload + 10, active->targetMac(), 6) != 0) return;
  active->heard(static_cast<int8_t>(pkt->rx_ctrl.rssi), static_cast<uint8_t>(pkt->rx_ctrl.channel));
}

class BleCallback final : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice device) override {
    if (!active) return;
    BLEAddress address = device.getAddress();
    if (memcmp(address.getNative(), active->targetMac(), 6) == 0) {
      active->heard(static_cast<int8_t>(device.getRSSI()), 0);
    }
  }
};
BleCallback bleCallback;

void formatMac(const uint8_t* m, char* out, size_t size) {
  snprintf(out, size, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

}  // namespace

FoxHuntActivity::FoxHuntActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, const uint8_t mac[6],
                                 const bool ble, const uint8_t ch)
    : Activity("FoxHunt", renderer, mappedInput), preset(true) {
  memcpy(target.mac, mac, 6);
  target.ble = ble;
  target.channel = ch;
  formatMac(mac, target.label, sizeof(target.label));
}

void FoxHuntActivity::heard(const int8_t rssi, const uint8_t ch) {
  portENTER_CRITICAL(&mux);
  lastRssi = rssi;
  lastHeardMs = millis();
  packets = packets + 1;
  portEXIT_CRITICAL(&mux);
  if (ch && !channelLocked) {
    channel = ch;
    channelLocked = true;  // stop hopping once the target is heard
  }
}

void FoxHuntActivity::onEnter() {
  Activity::onEnter();
  active = this;
  if (preset) {
    startHunt();
  } else {
    loadCandidates();
    state = PICK;
  }
  requestUpdate();
}

void FoxHuntActivity::onExit() {
  stopHunt();
  active = nullptr;
  Activity::onExit();
}

void FoxHuntActivity::loadCandidates() {
  candidateCount = 0;
  for (const TargetType type : {TargetType::STA, TargetType::AP, TargetType::BLE}) {
    Target* sorted[MAX_CANDIDATES];
    int n = 0;
    TARGETS.getSorted(type, sorted, MAX_CANDIDATES - candidateCount, n, 0);
    for (int i = 0; i < n && candidateCount < MAX_CANDIDATES; i++) {
      Candidate& c = candidates[candidateCount++];
      memcpy(c.mac, sorted[i]->mac, 6);
      c.ble = type == TargetType::BLE;
      c.channel = sorted[i]->channel;
      char mac[18];
      formatMac(c.mac, mac, sizeof(mac));
      const char* tag = type == TargetType::STA ? "STA" : type == TargetType::AP ? "AP " : "BLE";
      const char* name = type == TargetType::AP ? sorted[i]->ssid : sorted[i]->name;
      snprintf(c.label, sizeof(c.label), "%s %s %.12s", tag, mac, name);
    }
  }
  selected = 0;
}

void FoxHuntActivity::startHunt() {
  lastRssi = -127;
  lastHeardMs = 0;
  packets = 0;
  smoothed = -100.0f;
  best = -127.0f;
  historyCount = 0;
  channel = target.channel ? target.channel : 1;
  channelLocked = target.channel != 0;
  if (target.ble) {
    if (!RADIO.ensureBle()) return;
    BLEScan* scan = BLEDevice::getScan();
    scan->setAdvertisedDeviceCallbacks(&bleCallback, /*wantDuplicates=*/true);
    scan->setActiveScan(false);
    scan->setInterval(100);
    scan->setWindow(99);
    scan->clearResults();
    scan->start(0, nullptr, true);
  } else {
    if (!RADIO.ensureWifi()) return;
    WiFi.disconnect();
    esp_wifi_set_promiscuous_rx_cb(wifiCallback);
    esp_wifi_set_promiscuous(true);
    esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  }
  radioUp = true;
  lastHopMs = lastSampleMs = millis();
  state = HUNTING;
}

void FoxHuntActivity::stopHunt() {
  if (!radioUp) return;
  if (target.ble) {
    BLEDevice::getScan()->stop();
    BLEDevice::getScan()->clearResults();
  } else {
    esp_wifi_set_promiscuous(false);
  }
  RADIO.shutdown();
  radioUp = false;
}

void FoxHuntActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    if (state == HUNTING && !preset) {
      stopHunt();
      state = PICK;
      requestUpdate();
    } else {
      finish();
    }
    return;
  }

  if (state == PICK) {
    buttonNavigator.onNext([this] {
      if (candidateCount) selected = ButtonNavigator::nextIndex(selected, candidateCount);
      requestUpdate();
    });
    buttonNavigator.onPrevious([this] {
      if (candidateCount) selected = ButtonNavigator::previousIndex(selected, candidateCount);
      requestUpdate();
    });
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) && candidateCount) {
      target = candidates[selected];
      startHunt();
      requestUpdate();
    }
    return;
  }

  const unsigned long now = millis();
  // Lost for a while: hop again, the device may have changed channel.
  if (!target.ble && channelLocked && lastHeardMs && now - lastHeardMs > 15000) channelLocked = false;
  if (!target.ble && !channelLocked && now - lastHopMs >= HOP_MS) {
    lastHopMs = now;
    channel = channel >= 13 ? 1 : channel + 1;
    esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  } else if (!target.ble && channelLocked) {
    uint8_t current = 0;
    wifi_second_chan_t second;
    esp_wifi_get_channel(&current, &second);
    if (current != channel) esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  }

  if (now - lastSampleMs >= SAMPLE_MS) {
    lastSampleMs = now;
    portENTER_CRITICAL(&mux);
    const int8_t rssi = lastRssi;
    const uint32_t heardAt = lastHeardMs;
    portEXIT_CRITICAL(&mux);
    const bool fresh = heardAt && now - heardAt < 3000;
    RenderLock lock;
    if (fresh) {
      smoothed = smoothed < -99.0f ? rssi : smoothed * 0.6f + rssi * 0.4f;
      best = std::max(best, smoothed);
    }
    const int8_t sample = fresh ? static_cast<int8_t>(smoothed) : -127;
    if (historyCount < HISTORY) {
      history[historyCount++] = sample;
    } else {
      memmove(history, history + 1, HISTORY - 1);
      history[HISTORY - 1] = sample;
    }
    requestUpdate();
  }
}

void FoxHuntActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight}, "Fox Hunt");
  if (state == PICK) {
    renderPicker();
  } else {
    renderHunt();
  }
  renderer.displayBuffer();
}

void FoxHuntActivity::renderPicker() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int w = renderer.getScreenWidth();
  const int top = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  if (candidateCount == 0) {
    renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2 - 20, "No targets yet");
    renderer.drawCenteredText(SMALL_FONT_ID, renderer.getScreenHeight() / 2 + 10,
                              "Run Full Sweep, or start from MAC Monitor");
  } else {
    GUI.drawList(renderer, Rect{0, top, w, renderer.getScreenHeight() - top - metrics.buttonHintsHeight},
                 candidateCount, selected, [this](int i) -> std::string { return candidates[i].label; });
  }
  const auto labels = mappedInput.mapLabels("Back", candidateCount ? "Hunt" : "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  GUI.drawSideButtonHints(renderer, "^", "v");
}

void FoxHuntActivity::renderHunt() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int w = renderer.getScreenWidth();
  int y = metrics.topPadding + metrics.headerHeight + 12;
  char buf[64];

  renderer.drawCenteredText(UI_10_FONT_ID, y, target.label, true, EpdFontFamily::BOLD);
  y += renderer.getLineHeight(UI_10_FONT_ID) + 6;
  const unsigned long ago = lastHeardMs ? (millis() - lastHeardMs) / 1000 : 0;
  if (target.ble) {
    snprintf(buf, sizeof(buf), "Bluetooth  |  %lu packets", static_cast<unsigned long>(packets));
  } else {
    snprintf(buf, sizeof(buf), "Wi-Fi ch%u %s  |  %lu packets", channel, channelLocked ? "" : "(searching)",
             static_cast<unsigned long>(packets));
  }
  renderer.drawCenteredText(SMALL_FONT_ID, y, buf);
  y += renderer.getLineHeight(SMALL_FONT_ID) + 20;

  const bool fresh = lastHeardMs && ago < 3;
  if (fresh) {
    snprintf(buf, sizeof(buf), "%d dBm", static_cast<int>(smoothed));
  } else {
    snprintf(buf, sizeof(buf), lastHeardMs ? "lost %lus" : "not heard yet", ago);
  }
  renderer.drawCenteredText(UI_12_FONT_ID, y, buf, true, EpdFontFamily::BOLD);
  y += renderer.getLineHeight(UI_12_FONT_ID) + 14;

  // Strength bar -100..-30 dBm; the tick marks the best level so far.
  const int barW = w - 40;
  renderer.drawRect(20, y, barW, 26);
  const auto toX = [barW](float dbm) { return static_cast<int>((std::clamp(dbm, -100.0f, -30.0f) + 100.0f) * (barW - 4) / 70.0f); };
  if (fresh) renderer.fillRect(22, y + 2, toX(smoothed), 22, true);
  if (best > -127.0f) renderer.drawLine(22 + toX(best), y - 5, 22 + toX(best), y + 31, true);
  y += 44;

  // Trend: newest on the right; walk the way the bars grow.
  const int graphH = 220;
  renderer.drawRect(0, y, w, graphH + 1);
  const int step = std::max(1, w / HISTORY);
  for (int i = 0; i < historyCount; i++) {
    if (history[i] <= -127) continue;
    const int h = static_cast<int>((std::clamp<int>(history[i], -100, -30) + 100) * graphH / 70);
    const int x = w - (historyCount - i) * step;
    if (x >= 0 && h > 0) renderer.fillRect(x, y + graphH - h, std::max(1, step - 1), h, true);
  }
  y += graphH + 8;
  snprintf(buf, sizeof(buf), "Best %d dBm: closer = higher bars", static_cast<int>(best > -127.0f ? best : -127.0f));
  renderer.drawCenteredText(SMALL_FONT_ID, y, buf);

  const auto labels = mappedInput.mapLabels(preset ? "Back" : "Targets", "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}
