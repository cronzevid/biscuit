#include "PingActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <WiFi.h>
#include <WiFiClient.h>

#include "MappedInputManager.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UITheme.h"
#include "activities/network/WifiSelectionActivity.h"
#include "fontIds.h"
#include "util/RadioManager.h"

void PingActivity::onEnter() {
  Activity::onEnter();
  state = TEXT_INPUT;
  results.clear();
  totalSent = 0;
  totalSuccess = 0;
  minRtt = 0;
  maxRtt = 0;
  totalRtt = 0;
  replyCount = 0;
  startedWifi = false;

  if (WiFi.status() == WL_CONNECTED) {
    askHost();
    return;
  }
  // Not on a network yet: join one first, like the mDNS browser.
  startedWifi = RADIO.getState() != RadioManager::RadioState::WIFI;
  RADIO.ensureWifi();
  startActivityForResult(std::make_unique<WifiSelectionActivity>(renderer, mappedInput),
                         [this](const ActivityResult& result) {
                           if (result.isCancelled || WiFi.status() != WL_CONNECTED) {
                             finish();
                             return;
                           }
                           askHost();
                         });
}

void PingActivity::askHost() {
  startActivityForResult(
      std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, "Ping Host/IP", "8.8.8.8", 253),
      [this](const ActivityResult& result) {
        if (result.isCancelled) {
          finish();
          return;
        }
        targetHost = std::get<KeyboardResult>(result.data).text;
        if (targetHost.empty() || !startSession()) {
          finish();
          return;
        }
        state = PINGING;
        requestUpdate();
      });
}

void PingActivity::onExit() {
  stopSession();
  if (startedWifi) RADIO.shutdown();
  Activity::onExit();
}

bool PingActivity::startSession() {
  IPAddress ip;
  if (!WiFi.hostByName(targetHost.c_str(), ip)) {
    LOG_ERR("PING", "Cannot resolve %s", targetHost.c_str());
    return false;
  }
  esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
  IP_ADDR4(&config.target_addr, ip[0], ip[1], ip[2], ip[3]);
  config.count = ESP_PING_COUNT_INFINITE;
  config.interval_ms = PING_INTERVAL_MS;
  config.timeout_ms = 1500;

  esp_ping_callbacks_t callbacks = {};
  callbacks.cb_args = this;
  callbacks.on_ping_success = onPingSuccess;
  callbacks.on_ping_timeout = onPingTimeout;
  if (esp_ping_new_session(&config, &callbacks, &pingHandle) != ESP_OK) {
    pingHandle = nullptr;
    return false;
  }
  esp_ping_start(pingHandle);
  return true;
}

void PingActivity::stopSession() {
  if (!pingHandle) return;
  esp_ping_stop(pingHandle);
  esp_ping_delete_session(pingHandle);  // waits for the ping task, so no callback runs after this
  pingHandle = nullptr;
}

void PingActivity::onPingSuccess(esp_ping_handle_t handle, void* self) {
  uint32_t elapsed = 0;
  esp_ping_get_profile(handle, ESP_PING_PROF_TIMEGAP, &elapsed, sizeof(elapsed));
  static_cast<PingActivity*>(self)->pushReply(true, elapsed);
}

void PingActivity::onPingTimeout(esp_ping_handle_t, void* self) { static_cast<PingActivity*>(self)->pushReply(false, 0); }

void PingActivity::pushReply(const bool ok, const uint32_t rttMs) {
  portENTER_CRITICAL(&replyMux);
  if (replyCount < static_cast<int>(sizeof(replies) / sizeof(replies[0]))) {
    replies[replyCount].success = ok;
    replies[replyCount].rttMs = rttMs;
    replyCount++;
  }
  portEXIT_CRITICAL(&replyMux);
}

void PingActivity::drainReplies() {
  PingResult got[sizeof(replies) / sizeof(replies[0])];
  portENTER_CRITICAL(&replyMux);
  const int n = replyCount;
  for (int i = 0; i < n; i++) got[i] = replies[i];
  replyCount = 0;
  portEXIT_CRITICAL(&replyMux);
  if (n == 0) return;

  {
    RenderLock lock;  // results is read by render()
    for (int i = 0; i < n; i++) {
      results.push_back(got[i]);
      if (static_cast<int>(results.size()) > MAX_DISPLAY_RESULTS) results.erase(results.begin());
    }
  }
  for (int i = 0; i < n; i++) {
    totalSent++;
    if (!got[i].success) continue;
    const unsigned long rtt = got[i].rttMs;
    totalSuccess++;
    totalRtt += rtt;
    if (totalSuccess == 1 || rtt < minRtt) minRtt = rtt;
    if (totalSuccess == 1 || rtt > maxRtt) maxRtt = rtt;
  }
  requestUpdate();
}

void PingActivity::loop() {
  if (state == PINGING) {
    if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
      stopSession();
      drainReplies();
      state = SUMMARY;
      requestUpdate();
      return;
    }

    drainReplies();
    return;
  }

  if (state == SUMMARY) {
    if (mappedInput.wasPressed(MappedInputManager::Button::Back) ||
        mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
      finish();
    }
  }
}

void PingActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();

  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_PING_TOOL));

  switch (state) {
    case TEXT_INPUT:
      break;
    case PINGING:
      renderPinging();
      break;
    case SUMMARY:
      renderSummary();
      break;
  }

  renderer.displayBuffer();
}

void PingActivity::renderPinging() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  int y = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing * 2;
  const int lineH = renderer.getLineHeight(UI_10_FONT_ID);

  // Show target
  std::string hostLine = "Target: " + targetHost;
  renderer.drawText(UI_10_FONT_ID, metrics.contentSidePadding, y, hostLine.c_str());
  y += lineH + 5;

  // Show recent results
  for (auto& r : results) {
    char buf[64];
    if (r.success) {
      snprintf(buf, sizeof(buf), "Reply: %lu ms", r.rttMs);
    } else {
      snprintf(buf, sizeof(buf), "Timeout");
    }
    renderer.drawText(UI_10_FONT_ID, metrics.contentSidePadding, y, buf);
    y += lineH;
  }

  y += 10;
  // Stats line
  if (totalSent > 0) {
    int lossPercent = ((totalSent - totalSuccess) * 100) / totalSent;
    unsigned long avgRtt = totalSuccess > 0 ? totalRtt / totalSuccess : 0;
    char statsBuf[128];
    snprintf(statsBuf, sizeof(statsBuf), "Sent:%d OK:%d Loss:%d%%", totalSent, totalSuccess, lossPercent);
    renderer.drawText(UI_10_FONT_ID, metrics.contentSidePadding, y, statsBuf);
    y += lineH;

    if (totalSuccess > 0) {
      char rttBuf[80];
      snprintf(rttBuf, sizeof(rttBuf), "Min:%lu Avg:%lu Max:%lu ms", minRtt, avgRtt, maxRtt);
      renderer.drawText(UI_10_FONT_ID, metrics.contentSidePadding, y, rttBuf);
    }
  }

  const auto labels = mappedInput.mapLabels("Summary", "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void PingActivity::renderSummary() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageHeight = renderer.getScreenHeight();
  const int lineH = renderer.getLineHeight(UI_10_FONT_ID);
  int y = pageHeight / 2 - lineH * 3;

  renderer.drawCenteredText(UI_12_FONT_ID, y, tr(STR_PING_SUMMARY), true, EpdFontFamily::BOLD);
  y += 40;

  std::string hostLine = "Host: " + targetHost;
  renderer.drawCenteredText(UI_10_FONT_ID, y, hostLine.c_str());
  y += lineH + 5;

  char buf[80];
  snprintf(buf, sizeof(buf), "Sent: %d  Received: %d", totalSent, totalSuccess);
  renderer.drawCenteredText(UI_10_FONT_ID, y, buf);
  y += lineH + 5;

  if (totalSent > 0) {
    int loss = ((totalSent - totalSuccess) * 100) / totalSent;
    snprintf(buf, sizeof(buf), "Packet Loss: %d%%", loss);
    renderer.drawCenteredText(UI_10_FONT_ID, y, buf);
    y += lineH + 5;
  }

  if (totalSuccess > 0) {
    unsigned long avg = totalRtt / totalSuccess;
    snprintf(buf, sizeof(buf), "RTT min/avg/max: %lu/%lu/%lu ms", minRtt, avg, maxRtt);
    renderer.drawCenteredText(UI_10_FONT_ID, y, buf);
  }

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}
