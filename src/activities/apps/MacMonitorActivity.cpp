#include "MacMonitorActivity.h"

#include <GfxRenderer.h>
#include <WiFi.h>
#include <esp_wifi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "FoxHuntActivity.h"
#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/RadioManager.h"

namespace {

MacMonitorActivity* active = nullptr;
constexpr unsigned long HOP_MS = 300;
constexpr uint32_t NEW_FOR_MS = 60000;

void wifiCallback(void* buf, wifi_promiscuous_pkt_type_t type) {
  if (!active || !buf || type == WIFI_PKT_CTRL) return;
  const auto* pkt = static_cast<const wifi_promiscuous_pkt_t*>(buf);
  if (pkt->rx_ctrl.sig_len < 24) return;
  const uint8_t* transmitter = pkt->payload + 10;  // address 2
  if (transmitter[0] & 0x01) return;               // group addresses never transmit
  active->heard(transmitter, static_cast<int8_t>(pkt->rx_ctrl.rssi), static_cast<uint8_t>(pkt->rx_ctrl.channel));
}

}  // namespace

void MacMonitorActivity::heard(const uint8_t* mac, const int8_t rssi, const uint8_t ch) {
  const uint32_t now = millis();
  portENTER_CRITICAL(&mux);
  int slot = -1;
  for (int i = 0; i < count; i++) {
    if (memcmp(entries[i].mac, mac, 6) == 0) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    if (count < CAPACITY) {
      slot = count++;
    } else {  // full: reuse the longest-silent entry
      slot = 0;
      for (int i = 1; i < count; i++) {
        if (entries[i].lastSeenMs < entries[slot].lastSeenMs) slot = i;
      }
    }
    memcpy(entries[slot].mac, mac, 6);
    entries[slot].packets = 0;
    entries[slot].firstSeenMs = now;
  }
  Entry& e = entries[slot];
  e.packets++;
  e.rssi = rssi;
  e.channel = ch;
  e.lastSeenMs = now;
  portEXIT_CRITICAL(&mux);
}

void MacMonitorActivity::onEnter() {
  Activity::onEnter();
  count = 0;
  shownCount = 0;
  selected = 0;
  active = this;
  resume();
  requestUpdate();
}

void MacMonitorActivity::resume() {
  if (!RADIO.ensureWifi()) return;
  WiFi.disconnect();
  esp_wifi_set_promiscuous_rx_cb(wifiCallback);
  esp_wifi_set_promiscuous(true);
  radioUp = true;
  lastHopMs = millis();
}

void MacMonitorActivity::onExit() {
  if (radioUp) {
    esp_wifi_set_promiscuous(false);
    RADIO.shutdown();
    radioUp = false;
  }
  active = nullptr;
  Activity::onExit();
}

void MacMonitorActivity::refresh() {
  Entry copy[CAPACITY];
  portENTER_CRITICAL(&mux);
  const int n = count;
  memcpy(copy, entries, sizeof(Entry) * n);
  portEXIT_CRITICAL(&mux);
  std::sort(copy, copy + n, [](const Entry& a, const Entry& b) { return a.lastSeenMs > b.lastSeenMs; });
  RenderLock lock;
  memcpy(shown, copy, sizeof(Entry) * n);
  shownCount = n;
  if (selected >= shownCount) selected = shownCount ? shownCount - 1 : 0;
}

void MacMonitorActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    finish();
    return;
  }
  buttonNavigator.onNext([this] {
    if (shownCount) selected = ButtonNavigator::nextIndex(selected, shownCount);
    requestUpdate();
  });
  buttonNavigator.onPrevious([this] {
    if (shownCount) selected = ButtonNavigator::previousIndex(selected, shownCount);
    requestUpdate();
  });
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) && shownCount) {
    const Entry target = shown[selected];
    // Fox Hunt takes the radio; resume monitoring when it returns.
    esp_wifi_set_promiscuous(false);
    RADIO.shutdown();
    radioUp = false;
    startActivityForResult(std::make_unique<FoxHuntActivity>(renderer, mappedInput, target.mac, false, target.channel),
                           [this](const ActivityResult&) {
                             active = this;
                             resume();
                             requestUpdate();
                           });
    return;
  }

  const unsigned long now = millis();
  if (radioUp && now - lastHopMs >= HOP_MS) {
    lastHopMs = now;
    channel = channel >= 13 ? 1 : channel + 1;
    esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  }
  if (now - lastRefreshMs >= 2000) {
    lastRefreshMs = now;
    refresh();
    requestUpdate();
  }
}

void MacMonitorActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int w = renderer.getScreenWidth();
  const int h = renderer.getScreenHeight();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, w, metrics.headerHeight}, "MAC Monitor");
  int y = metrics.topPadding + metrics.headerHeight + 4;
  const uint32_t now = millis();
  int fresh = 0;
  int randomized = 0;
  for (int i = 0; i < shownCount; i++) {
    fresh += now - shown[i].firstSeenMs < NEW_FOR_MS;
    randomized += (shown[i].mac[0] & 0x02) != 0;
  }
  char status[64];
  snprintf(status, sizeof(status), "%d devices  |  %d new (1 min)  |  %d randomized  |  ch%u", shownCount, fresh,
           randomized, channel);
  renderer.drawText(SMALL_FONT_ID, 8, y, status);
  y += renderer.getLineHeight(SMALL_FONT_ID) + 6;

  if (shownCount == 0) {
    renderer.drawCenteredText(UI_10_FONT_ID, h / 2, "Listening on channels 1-13...");
  } else {
    GUI.drawList(
        renderer, Rect{0, y, w, h - y - metrics.buttonHintsHeight}, shownCount, selected,
        [this, now](int i) -> std::string {
          const uint8_t* m = shown[i].mac;
          char line[48];
          snprintf(line, sizeof(line), "%02X:%02X:%02X:%02X:%02X:%02X%s%s", m[0], m[1], m[2], m[3], m[4], m[5],
                   now - shown[i].firstSeenMs < NEW_FOR_MS ? "  NEW" : "", (m[0] & 0x02) ? "  rand" : "");
          return line;
        },
        [this, now](int i) -> std::string {
          const Entry& e = shown[i];
          char line[64];
          snprintf(line, sizeof(line), "%lu pkts  ch%u  %d dBm  seen %lus ago  first %lum ago",
                   static_cast<unsigned long>(e.packets), e.channel, e.rssi,
                   static_cast<unsigned long>((now - e.lastSeenMs) / 1000),
                   static_cast<unsigned long>((now - e.firstSeenMs) / 60000));
          return line;
        });
  }
  const auto labels = mappedInput.mapLabels("Back", shownCount ? "Fox hunt" : "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  GUI.drawSideButtonHints(renderer, "^", "v");
  renderer.displayBuffer();
}
