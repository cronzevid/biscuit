#include "CsiMotionActivity.h"

#include <GfxRenderer.h>
#include <Logging.h>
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

CsiMotionActivity* active = nullptr;
const uint8_t* targetBssid = nullptr;

void csiCallback(void* ctx, wifi_csi_info_t* info) {
  if (!active || !info || !info->buf || !targetBssid || memcmp(info->mac, targetBssid, 6) != 0) return;
  active->enqueue(info->buf, info->len, info->rx_ctrl.rssi, info->first_word_invalid);
}

const char* stateName(const CsiMotionModel::State s) {
  switch (s) {
    case CsiMotionModel::State::CALIBRATING: return "Calibrating";
    case CsiMotionModel::State::INSUFFICIENT_SAMPLES: return "Too few packets";
    case CsiMotionModel::State::STILL: return "Still";
    case CsiMotionModel::State::POSSIBLE_MOTION: return "Possible motion";
    case CsiMotionModel::State::MOTION: return "MOTION";
  }
  return "?";
}

}  // namespace

void CsiMotionActivity::enqueue(const int8_t* buf, const uint16_t len, const int8_t rssi, const bool firstWordInvalid) {
  portENTER_CRITICAL(&queueMux);
  const uint8_t next = static_cast<uint8_t>((writeIndex + 1) % QUEUE);
  if (next == readIndex) {
    dropped = dropped + 1;
  } else {
    Sample& s = queue[writeIndex];
    s.length = std::min<uint16_t>(len, sizeof(s.iq));
    memcpy(s.iq, buf, s.length);
    s.rssi = rssi;
    s.firstWordInvalid = firstWordInvalid;
    s.timestampMs = millis();
    writeIndex = next;
    accepted = accepted + 1;
  }
  portEXIT_CRITICAL(&queueMux);
}

void CsiMotionActivity::onEnter() {
  Activity::onEnter();
  state = SCANNING;
  aps.clear();
  selected = 0;
  active = this;
  requestUpdate();
  scanAps();
}

void CsiMotionActivity::onExit() {
  stopCsi();
  active = nullptr;
  if (radioUp) RADIO.shutdown();
  radioUp = false;
  Activity::onExit();
}

void CsiMotionActivity::scanAps() {
  if (!RADIO.ensureWifi()) {
    state = FAILED;
    requestUpdate();
    return;
  }
  radioUp = true;
  WiFi.disconnect();
  const int n = WiFi.scanNetworks(false, false);
  std::vector<Ap> found;
  for (int i = 0; i < n; i++) {
    const uint8_t* bssid = WiFi.BSSID(i);
    if (!bssid) continue;
    Ap ap;
    ap.ssid = WiFi.SSID(i).c_str();
    if (ap.ssid.empty()) ap.ssid = "(hidden)";
    memcpy(ap.bssid, bssid, 6);
    ap.channel = static_cast<uint8_t>(WiFi.channel(i));
    ap.rssi = static_cast<int8_t>(WiFi.RSSI(i));
    found.push_back(std::move(ap));
  }
  WiFi.scanDelete();
  std::sort(found.begin(), found.end(), [](const Ap& a, const Ap& b) { return a.rssi > b.rssi; });
  {
    RenderLock lock;
    aps = std::move(found);
    state = PICK_AP;
  }
  requestUpdate();
}

bool CsiMotionActivity::startCsi() {
  readIndex = 0;
  writeIndex = 0;
  accepted = 0;
  dropped = 0;
  targetBssid = target.bssid;
  model.reset(millis());
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(target.channel, WIFI_SECOND_CHAN_NONE);
  wifi_csi_config_t config = {};
  // One stable 64-tone layout: L-LTF only (mixing HT-LTF/STBC changes the vector length).
  config.lltf_en = true;
  config.htltf_en = false;
  config.stbc_htltf2_en = false;
  config.ltf_merge_en = false;
  config.channel_filter_en = false;
  config.manu_scale = false;
  config.shift = 0;
  config.dump_ack_en = false;
  if (esp_wifi_set_csi_rx_cb(csiCallback, nullptr) != ESP_OK || esp_wifi_set_csi_config(&config) != ESP_OK ||
      esp_wifi_set_csi(true) != ESP_OK) {
    stopCsi();
    return false;
  }
  return true;
}

void CsiMotionActivity::stopCsi() {
  if (state != MONITOR) return;
  esp_wifi_set_csi(false);
  esp_wifi_set_csi_rx_cb(nullptr, nullptr);
  esp_wifi_set_promiscuous(false);
  targetBssid = nullptr;
}

void CsiMotionActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    if (state == MONITOR) {
      stopCsi();
      state = PICK_AP;
      requestUpdate();
    } else {
      finish();
    }
    return;
  }

  if (state == PICK_AP) {
    const int count = static_cast<int>(aps.size());
    buttonNavigator.onNext([this, count] {
      if (count) selected = ButtonNavigator::nextIndex(selected, count);
      requestUpdate();
    });
    buttonNavigator.onPrevious([this, count] {
      if (count) selected = ButtonNavigator::previousIndex(selected, count);
      requestUpdate();
    });
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      if (count == 0) {
        state = SCANNING;
        requestUpdate();
        scanAps();
        return;
      }
      target = aps[selected];
      state = MONITOR;  // before startCsi(): stopCsi() on failure checks it
      if (!startCsi()) state = FAILED;
      requestUpdate();
    }
    return;
  }

  if (state != MONITOR) return;
  // Feed the model off the Wi-Fi task: floating point (soft-float on the C3) is too slow there.
  while (true) {
    Sample s;
    portENTER_CRITICAL(&queueMux);
    const bool empty = readIndex == writeIndex;
    if (!empty) {
      s = queue[readIndex];
      readIndex = static_cast<uint8_t>((readIndex + 1) % QUEUE);
    }
    portEXIT_CRITICAL(&queueMux);
    if (empty) break;
    model.addSample(s.iq, s.length, s.rssi, s.timestampMs, s.firstWordInvalid,
                    CsiMotionModel::SampleEncoding::SIGNED_8_IMAG_REAL);
  }
  const unsigned long now = millis();
  model.tick(now, accepted, dropped);
  if (now - lastRenderMs >= 1000) {
    lastRenderMs = now;
    requestUpdate();
  }
}

void CsiMotionActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                 "Motion (Wi-Fi CSI)");
  const int midY = renderer.getScreenHeight() / 2;
  if (state == SCANNING) {
    renderer.drawCenteredText(UI_10_FONT_ID, midY, "Scanning access points...");
  } else if (state == FAILED) {
    renderer.drawCenteredText(UI_10_FONT_ID, midY, "Wi-Fi/CSI unavailable (RF silence?)");
  } else if (state == PICK_AP) {
    renderPicker();
  } else {
    renderMonitor();
  }
  if (state != PICK_AP && state != MONITOR) {
    const auto labels = mappedInput.mapLabels("Back", "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }
  renderer.displayBuffer();
}

void CsiMotionActivity::renderPicker() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int w = renderer.getScreenWidth();
  int y = metrics.topPadding + metrics.headerHeight + 4;
  renderer.drawText(SMALL_FONT_ID, 8, y, "Pick a busy AP across the room you watch");
  y += renderer.getLineHeight(SMALL_FONT_ID) + 6;
  if (aps.empty()) {
    renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2, "No access points found");
  } else {
    GUI.drawList(
        renderer, Rect{0, y, w, renderer.getScreenHeight() - y - metrics.buttonHintsHeight}, static_cast<int>(aps.size()),
        selected, [this](int i) -> std::string { return aps[i].ssid; },
        [this](int i) -> std::string {
          char buf[32];
          snprintf(buf, sizeof(buf), "ch%u  %d dBm", aps[i].channel, aps[i].rssi);
          return buf;
        });
  }
  const auto labels = mappedInput.mapLabels("Back", aps.empty() ? "Rescan" : "Watch", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  GUI.drawSideButtonHints(renderer, "^", "v");
}

void CsiMotionActivity::renderMonitor() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int w = renderer.getScreenWidth();
  const uint32_t now = millis();
  int y = metrics.topPadding + metrics.headerHeight + 12;
  char buf[64];

  snprintf(buf, sizeof(buf), "%.20s  ch%u", target.ssid.c_str(), target.channel);
  renderer.drawCenteredText(SMALL_FONT_ID, y, buf);
  y += renderer.getLineHeight(SMALL_FONT_ID) + 16;

  const auto st = model.state();
  if (st == CsiMotionModel::State::CALIBRATING) {
    snprintf(buf, sizeof(buf), "Calibrating %u%% - keep still", model.calibrationPercent(now));
  } else {
    snprintf(buf, sizeof(buf), "%s", stateName(st));
  }
  renderer.drawCenteredText(UI_12_FONT_ID, y, buf, true, EpdFontFamily::BOLD);
  y += renderer.getLineHeight(UI_12_FONT_ID) + 16;

  // Motion score bar (0..100) with the model's two thresholds.
  const int barW = w - 40;
  renderer.drawRect(20, y, barW, 24);
  const int fill = std::min<int>(model.motionScore(), 100) * (barW - 4) / 100;
  if (fill > 0) renderer.fillRect(22, y + 2, fill, 20, true);
  for (const int t : {CsiMotionModel::kPossibleMotionThreshold, CsiMotionModel::kMotionThreshold}) {
    const int x = 20 + t * barW / 100;
    renderer.drawLine(x, y - 4, x, y + 28, true);
  }
  y += 36;
  snprintf(buf, sizeof(buf), "score %u  reliability %u%%  %u pkt/s  %d dBm", model.motionScore(), model.reliability(),
           model.samplesPerSecond(), model.rssi());
  renderer.drawCenteredText(SMALL_FONT_ID, y, buf);
  y += renderer.getLineHeight(SMALL_FONT_ID) + 12;

  // Score history, oldest left; 255 marks an unreliable second (dotted).
  const int graphH = 200;
  renderer.drawRect(0, y, w, graphH + 1);
  const uint8_t* history = model.history();
  const size_t head = model.historyHead();
  const size_t n = CsiMotionModel::kHistorySize;
  const int step = std::max(1, w / static_cast<int>(n));
  for (size_t i = 0; i < n; i++) {
    const uint8_t v = history[(head + i) % n];
    const int x = static_cast<int>(i) * step;
    if (v == 255) {
      renderer.drawPixel(x, y + graphH - 2, true);
    } else if (v > 0) {
      const int h = std::min<int>(v, 100) * graphH / 100;
      renderer.fillRect(x, y + graphH - h, std::max(1, step - 1), h, true);
    }
  }

  const auto labels = mappedInput.mapLabels("Stop", "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}
