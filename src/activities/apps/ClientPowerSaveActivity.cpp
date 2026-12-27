#include "ClientPowerSaveActivity.h"

#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <WiFi.h>
#include <esp_chip_info.h>
#include <esp_idf_version.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <sdkconfig.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/RadioManager.h"

using PmClient = wifipm::Client;  // Arduino has a global Client class
using wifipm::Confidence;
using wifipm::Event;
using wifipm::Link;
using wifipm::Pm;

namespace {

ClientPowerSaveActivity* active = nullptr;
wifi_promiscuous_filter_t previousFilter = {};
wifi_promiscuous_filter_t previousCtrlFilter = {};
constexpr const char* EVENT_LOG = "/biscuit/logs/eventlog.csv";  // the Event Logger app's file

void wifiCallback(void* buf, const wifi_promiscuous_pkt_type_t type) {
  ClientPowerSaveActivity* self = active;
  if (!self || !buf) return;
  if (type == WIFI_PKT_MISC) {  // PPDU the C3 cannot decode (HE, >1 spatial stream...): header only, no payload
    self->onUndecodable();
    return;
  }
  const auto* pkt = static_cast<const wifi_promiscuous_pkt_t*>(buf);
  uint16_t len = pkt->rx_ctrl.sig_len;
  len = len >= 4 ? len - 4 : 0;  // sig_len includes the FCS
  wifipm::Frame f;
  if (!wifipm::parse(pkt->payload, len, f) || f.kind == wifipm::Frame::OTHER) return;
  self->onFrame(f, static_cast<int8_t>(pkt->rx_ctrl.rssi), static_cast<uint64_t>(esp_timer_get_time()));
}

void fmtMac(char* out, const size_t size, const uint8_t* m) {
  snprintf(out, size, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

const char* pmName(const Pm pm) {
  switch (pm) {
    case Pm::ACTIVE: return "active";
    case Pm::POWER_SAVE: return "power save";
    default: return "unknown";
  }
}

const char* confidenceName(const Confidence c) {
  switch (c) {
    case Confidence::kHigh: return "high";
    case Confidence::kMedium: return "medium";
    case Confidence::kLow: return "low";
    default: return "none";
  }
}

const char* linkName(const Link l) {
  switch (l) {
    case Link::ASSOCIATED: return "ASSOC";
    case Link::BSS: return "BSS";
    default: return "NEAR";
  }
}

const char* evidenceName(const wifipm::AssocEvidence e) {
  switch (e) {
    case wifipm::AssocEvidence::ASSOC_RESP: return "association response";
    case wifipm::AssocEvidence::DATA: return "data frames with the AP";
    case wifipm::AssocEvidence::PS_POLL: return "PS-Poll to the AP";
    default: return "none";
  }
}

const char* errName(const esp_err_t e) { return e == ESP_OK ? "OK" : esp_err_to_name(e); }

void describeEvent(const Event& e, char* out, const size_t size) {
  switch (e.kind) {
    case Event::TO_PS: snprintf(out, size, "-> power save (active %lu ms)", static_cast<unsigned long>(e.value)); break;
    case Event::TO_ACTIVE: snprintf(out, size, "-> active (PS %lu ms)", static_cast<unsigned long>(e.value)); break;
    case Event::PS_POLL: snprintf(out, size, "PS-Poll, AID %lu", static_cast<unsigned long>(e.value)); break;
    case Event::TIM_SET: snprintf(out, size, "AP TIM: frames buffered"); break;
    case Event::TIM_CLEAR: snprintf(out, size, "AP TIM cleared"); break;
    case Event::DELIVERY:
      if (e.value) {
        snprintf(out, size, "AP delivered %lu ms after TIM", static_cast<unsigned long>(e.value));
      } else {
        snprintf(out, size, "AP sent data while client in PS");
      }
      break;
    case Event::AID: snprintf(out, size, "AID %lu observed", static_cast<unsigned long>(e.value)); break;
    case Event::ASSOCIATED:
      snprintf(out, size, "associated (%s)", evidenceName(static_cast<wifipm::AssocEvidence>(e.value)));
      break;
    case Event::LEFT: snprintf(out, size, "deauth/disassoc frame"); break;
    case Event::MARKER: snprintf(out, size, "----- step %lu -----", static_cast<unsigned long>(e.value)); break;
  }
}

struct Lines {
  GfxRenderer& r;
  int y;
  int lineHeight;
  void add(const char* text) {
    r.drawText(SMALL_FONT_ID, 8, y, text);
    y += lineHeight;
  }
  void gap() { y += lineHeight / 2; }
};

}  // namespace

void ClientPowerSaveActivity::onFrame(const wifipm::Frame& f, const int8_t rssi, const uint64_t tUs) {
  portENTER_CRITICAL(&mux);
  session.onFrame(f, rssi, tUs);
  portEXIT_CRITICAL(&mux);
}

void ClientPowerSaveActivity::onUndecodable() {
  portENTER_CRITICAL(&mux);
  session.onUndecodable();
  portEXIT_CRITICAL(&mux);
}

void ClientPowerSaveActivity::onEnter() {
  Activity::onEnter();
  state = SCANNING;
  view = CLIENTS;
  aps.clear();
  selected = 0;
  active = this;
  requestUpdate();
  scanAps();
}

void ClientPowerSaveActivity::onExit() {
  stopRecording();
  stopMonitor();
  active = nullptr;
  if (radioUp) RADIO.shutdown();
  radioUp = false;
  Activity::onExit();
}

void ClientPowerSaveActivity::scanAps() {
  if (!RADIO.ensureWifi()) {
    state = FAILED;
    requestUpdate();
    return;
  }
  radioUp = true;
  WiFi.disconnect();
  const int n = WiFi.scanNetworks(false, true);
  std::vector<Ap> found;
  for (int i = 0; i < n; i++) {
    const auto* rec = static_cast<const wifi_ap_record_t*>(WiFi.getScanInfoByIndex(i));
    if (!rec) continue;
    Ap ap;
    ap.ssid = reinterpret_cast<const char*>(rec->ssid);
    if (ap.ssid.empty()) ap.ssid = "(hidden)";
    memcpy(ap.bssid, rec->bssid, 6);
    ap.channel = rec->primary;
    ap.second = rec->second;
    ap.rssi = rec->rssi;
    ap.phy11n = rec->phy_11n;
    ap.phy11ax = rec->phy_11ax;
    found.push_back(std::move(ap));
  }
  WiFi.scanDelete();
  std::sort(found.begin(), found.end(), [](const Ap& a, const Ap& b) { return a.rssi > b.rssi; });
  {
    RenderLock lock;
    aps = std::move(found);
    selected = 0;
    state = PICK_AP;
  }
  requestUpdate();
}

bool ClientPowerSaveActivity::startMonitor() {
  session.reset(target.bssid, static_cast<uint64_t>(esp_timer_get_time()));
  shown.reset(target.bssid, 0);
  hasFocus = false;
  selected = 0;
  view = CLIENTS;
  esp_wifi_get_promiscuous_filter(&previousFilter);
  esp_wifi_get_promiscuous_ctrl_filter(&previousCtrlFilter);
  wifi_promiscuous_filter_t filter = {};
  filter.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA | WIFI_PROMIS_FILTER_MASK_CTRL |
                       WIFI_PROMIS_FILTER_MASK_MISC;
  filterErr = esp_wifi_set_promiscuous_filter(&filter);
  wifi_promiscuous_filter_t ctrl = {};
  ctrl.filter_mask = WIFI_PROMIS_CTRL_FILTER_MASK_PSPOLL;
  ctrlFilterErr = esp_wifi_set_promiscuous_ctrl_filter(&ctrl);
  esp_wifi_set_promiscuous_rx_cb(wifiCallback);
  const esp_err_t err = esp_wifi_set_promiscuous(true);
  if (err != ESP_OK) {
    LOG_ERR("CPS", "promiscuous: %s", esp_err_to_name(err));
    filterErr = err;
    esp_wifi_set_promiscuous_rx_cb(nullptr);
    return false;
  }
  sniffing = true;
  // Follow a 40 MHz AP's secondary channel so its HT40 frames stay decodable.
  channelErr = esp_wifi_set_channel(target.channel, target.second);
  if (channelErr != ESP_OK) channelErr = esp_wifi_set_channel(target.channel, WIFI_SECOND_CHAN_NONE);
  psErr = esp_wifi_get_ps(&ownPs);
  return true;
}

void ClientPowerSaveActivity::stopMonitor() {
  if (!sniffing) return;
  esp_wifi_set_promiscuous(false);
  esp_wifi_set_promiscuous_rx_cb(nullptr);
  esp_wifi_set_promiscuous_filter(&previousFilter);
  esp_wifi_set_promiscuous_ctrl_filter(&previousCtrlFilter);
  sniffing = false;
}

void ClientPowerSaveActivity::refresh() {
  RenderLock lock;
  portENTER_CRITICAL(&mux);
  shown = session;
  portEXIT_CRITICAL(&mux);
  const int n = shown.clientCount();
  for (int i = 0; i < n; i++) order[i] = i;
  std::sort(order, order + n, [this](const int a, const int b) {
    const PmClient& x = shown.client(a);
    const PmClient& y = shown.client(b);
    if (x.link != y.link) return x.link > y.link;  // associated, then BSS, then nearby
    return x.lastSeenUs > y.lastSeenUs;
  });
  if (selected >= n) selected = n ? n - 1 : 0;
}

int ClientPowerSaveActivity::focusIndex() const { return hasFocus ? shown.findClient(focus) : -1; }

void ClientPowerSaveActivity::startRecording() {
  Storage.mkdir("/biscuit");
  Storage.mkdir("/biscuit/logs");
  snprintf(recordPath, sizeof(recordPath), "/biscuit/logs/pmtest_%lu.csv", millis());
  auto file = Storage.open(recordPath, O_WRITE | O_CREAT | O_TRUNC);
  if (!file) {
    recordPath[0] = '\0';
    return;
  }
  std::string ssid = target.ssid;
  std::replace(ssid.begin(), ssid.end(), ',', ' ');
  char bssid[18], client[18];
  fmtMac(bssid, sizeof(bssid), target.bssid);
  fmtMac(client, sizeof(client), focus);
  esp_chip_info_t chip;
  esp_chip_info(&chip);
  char line[192];
  file.print("# Biscuit client power-save test (passive capture)\n");
  snprintf(line, sizeof(line), "# ap,%s,%s,ch%u,second %d,11ax %d\n", ssid.c_str(), bssid, target.channel,
           static_cast<int>(target.second), target.phy11ax ? 1 : 0);
  file.print(line);
  snprintf(line, sizeof(line), "# client,%s\n", client);
  file.print(line);
  snprintf(line, sizeof(line), "# radio,%s rev %u,%s,filter %s,ps_poll_filter %s,channel %s\n", CONFIG_IDF_TARGET,
           chip.revision, esp_get_idf_version(), errName(filterErr), errName(ctrlFilterErr), errName(channelErr));
  file.print(line);
  file.print("# t_ms: since monitoring started. value: to_*: ms in previous mode; ap_delivery: ms after TIM (0 = no TIM);"
             " aid/ps_poll: AID; associated: evidence 1 assoc resp, 2 data, 3 PS-Poll; marker: step\n");
  file.print("t_ms,mac,event,value\n");
  file.close();
  portENTER_CRITICAL(&mux);
  nextEventToWrite = session.eventCount();
  portEXIT_CRITICAL(&mux);
  lostEvents = 0;
  step = 0;
  recording = true;
}

void ClientPowerSaveActivity::drainRecording() {
  if (!recording) return;
  Event batch[wifipm::Session::MAX_EVENTS];
  int k = 0;
  uint32_t lost = 0;
  portENTER_CRITICAL(&mux);
  const uint32_t count = session.eventCount();
  if (count - nextEventToWrite > wifipm::Session::MAX_EVENTS) {
    lost = count - nextEventToWrite - wifipm::Session::MAX_EVENTS;
    nextEventToWrite = count - wifipm::Session::MAX_EVENTS;
  }
  for (; nextEventToWrite < count; nextEventToWrite++) {
    if (session.event(nextEventToWrite, batch[k])) k++;
  }
  portEXIT_CRITICAL(&mux);
  if (!k && !lost) return;
  auto file = Storage.open(recordPath, O_WRITE | O_CREAT | O_APPEND);
  if (!file) return;
  char line[80];
  if (lost) {
    lostEvents += lost;
    snprintf(line, sizeof(line), "# lost %lu events (recording fell behind)\n", static_cast<unsigned long>(lost));
    file.print(line);
  }
  for (int i = 0; i < k; i++) {
    char mac[18];
    fmtMac(mac, sizeof(mac), batch[i].mac);
    snprintf(line, sizeof(line), "%lu,%s,%s,%lu\n", static_cast<unsigned long>(batch[i].tMs), mac,
             wifipm::eventName(batch[i].kind), static_cast<unsigned long>(batch[i].value));
    file.print(line);
  }
  file.close();
}

void ClientPowerSaveActivity::stopRecording() {
  if (!recording) return;
  drainRecording();
  recording = false;
  // Read from the live session: this also runs from onExit, where taking the render lock is not safe.
  PmClient c;
  uint16_t capture;
  uint32_t undecodable;
  portENTER_CRITICAL(&mux);
  const int fi = hasFocus ? session.findClient(focus) : -1;
  if (fi >= 0) c = session.client(fi);
  capture = session.captureRatioPermille();
  undecodable = session.undecodable;
  portEXIT_CRITICAL(&mux);
  if (fi < 0) return;
  char mac[18];
  fmtMac(mac, sizeof(mac), c.mac);
  char line[256];
  snprintf(line, sizeof(line),
           "# summary,client %s,to_ps %lu,to_active %lu,ps_poll %lu,tim_beacons %lu,ap_frames %lu,ap_frames_in_ps %lu,"
           "more_data %lu,last_tim_to_delivery_ms %lu,beacon_capture_permille %d,undecodable %lu,lost_events %lu\n",
           mac, static_cast<unsigned long>(c.toPs), static_cast<unsigned long>(c.toActive),
           static_cast<unsigned long>(c.psPolls), static_cast<unsigned long>(c.timAnnouncements),
           static_cast<unsigned long>(c.apFrames), static_cast<unsigned long>(c.apFramesInPs),
           static_cast<unsigned long>(c.moreData), static_cast<unsigned long>(c.lastTimToDeliveryMs),
           capture == 0xFFFF ? -1 : capture, static_cast<unsigned long>(undecodable),
           static_cast<unsigned long>(lostEvents));
  if (auto file = Storage.open(recordPath, O_WRITE | O_CREAT | O_APPEND)) {
    file.print(line);
    file.close();
  }
  if (auto log = Storage.open(EVENT_LOG, O_WRITE | O_CREAT | O_APPEND)) {
    snprintf(line, sizeof(line), "%llu,PM test %.20s %s: ->PS %lu ->active %lu PS-Poll %lu TIM %lu (%s)\n",
             static_cast<unsigned long long>(millis()), target.ssid.c_str(), mac, static_cast<unsigned long>(c.toPs),
             static_cast<unsigned long>(c.toActive), static_cast<unsigned long>(c.psPolls),
             static_cast<unsigned long>(c.timAnnouncements), recordPath + strlen("/biscuit/logs/"));
    log.print(line);
    log.close();
  }
}

void ClientPowerSaveActivity::loop() {
  const bool back = mappedInput.wasReleased(MappedInputManager::Button::Back);
  const bool confirm = mappedInput.wasReleased(MappedInputManager::Button::Confirm);

  if (state == SCANNING) return;
  if (state == FAILED) {
    if (back) finish();
    return;
  }

  if (state == PICK_AP) {
    if (back) {
      finish();
      return;
    }
    const int count = static_cast<int>(aps.size());
    buttonNavigator.onNext([this, count] {
      if (count) selected = ButtonNavigator::nextIndex(selected, count);
      requestUpdate();
    });
    buttonNavigator.onPrevious([this, count] {
      if (count) selected = ButtonNavigator::previousIndex(selected, count);
      requestUpdate();
    });
    if (confirm) {
      if (count == 0) {
        state = SCANNING;
        requestUpdate();
        scanAps();
        return;
      }
      target = aps[selected];
      state = AUTHORIZE;
      requestUpdate();
    }
    return;
  }

  if (state == AUTHORIZE) {
    if (back) {
      state = PICK_AP;
    } else if (confirm) {
      state = startMonitor() ? MONITOR : FAILED;
      lastRefreshMs = 0;
    }
    if (back || confirm) requestUpdate();
    return;
  }

  // MONITOR
  if (back) {
    if (view != CLIENTS) {
      view = CLIENTS;
    } else {
      stopRecording();
      stopMonitor();
      state = PICK_AP;
    }
    requestUpdate();
    return;
  }

  if (view == CLIENTS) {
    const int n = shown.clientCount();
    buttonNavigator.onNext([this, n] {
      if (n) selected = ButtonNavigator::nextIndex(selected, n);
      requestUpdate();
    });
    buttonNavigator.onPrevious([this, n] {
      if (n) selected = ButtonNavigator::previousIndex(selected, n);
      requestUpdate();
    });
    if (confirm && n) {
      const PmClient& c = shown.client(order[selected]);
      if (recording && memcmp(c.mac, focus, 6) != 0) stopRecording();  // a recording follows one client
      memcpy(focus, c.mac, 6);
      hasFocus = true;
      view = CLIENT;
      requestUpdate();
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Right)) {
      view = AP_INFO;
      requestUpdate();
    }
  } else if (view == CLIENT) {
    if (confirm) {
      if (recording) {
        stopRecording();
      } else {
        startRecording();
      }
      requestUpdate();
    }
    if (recording && mappedInput.wasReleased(MappedInputManager::Button::Right)) {
      portENTER_CRITICAL(&mux);
      session.mark(static_cast<uint64_t>(esp_timer_get_time()), ++step);
      portEXIT_CRITICAL(&mux);
      lastRefreshMs = 0;
    }
  }

  const unsigned long now = millis();
  if (now - lastRefreshMs >= 1000) {
    lastRefreshMs = now;
    drainRecording();
    refresh();
    requestUpdate();
  }
}

void ClientPowerSaveActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                 "Client Power Save");
  const int midY = renderer.getScreenHeight() / 2;
  if (state == SCANNING) {
    renderer.drawCenteredText(UI_10_FONT_ID, midY, "Scanning access points...");
  } else if (state == FAILED) {
    renderer.drawCenteredText(UI_10_FONT_ID, midY, "Wi-Fi monitor mode unavailable");
    renderer.drawCenteredText(SMALL_FONT_ID, midY + 30, "RF silence on, or the driver refused");
  } else if (state == PICK_AP) {
    renderPicker();
  } else if (state == AUTHORIZE) {
    renderAuthorize();
  } else if (view == CLIENT) {
    renderClient();
  } else if (view == AP_INFO) {
    renderApInfo();
  } else {
    renderClients();
  }
  if (state == SCANNING || state == FAILED) {
    const auto labels = mappedInput.mapLabels("Back", "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }
  renderer.displayBuffer();
}

void ClientPowerSaveActivity::renderPicker() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int w = renderer.getScreenWidth();
  int y = metrics.topPadding + metrics.headerHeight + 4;
  renderer.drawText(SMALL_FONT_ID, 8, y, "Pick YOUR test access point");
  y += renderer.getLineHeight(SMALL_FONT_ID) + 6;
  if (aps.empty()) {
    renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2, "No access points found");
  } else {
    GUI.drawList(
        renderer, Rect{0, y, w, renderer.getScreenHeight() - y - metrics.buttonHintsHeight},
        static_cast<int>(aps.size()), selected, [this](int i) -> std::string { return aps[i].ssid; },
        [this](int i) -> std::string {
          char buf[48];
          snprintf(buf, sizeof(buf), "ch%u%s  %d dBm%s", aps[i].channel,
                   aps[i].second == WIFI_SECOND_CHAN_NONE ? "" : " HT40", aps[i].rssi, aps[i].phy11ax ? "  Wi-Fi 6" : "");
          return buf;
        });
  }
  const auto labels = mappedInput.mapLabels("Back", aps.empty() ? "Rescan" : "Select", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  GUI.drawSideButtonHints(renderer, "^", "v");
}

void ClientPowerSaveActivity::renderAuthorize() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  Lines out{renderer, metrics.topPadding + metrics.headerHeight + 16, renderer.getLineHeight(SMALL_FONT_ID) + 2};
  char buf[64];
  snprintf(buf, sizeof(buf), "Network: %.24s (ch%u)", target.ssid.c_str(), target.channel);
  out.add(buf);
  out.gap();
  out.add("Only monitor networks and devices that you");
  out.add("own or are explicitly allowed to test.");
  out.gap();
  out.add("Biscuit only listens: it transmits nothing");
  out.add("while monitoring and never changes the");
  out.add("power state of other devices.");
  out.gap();
  out.add("Frames are read from the air on this channel.");
  out.add("Encrypted payloads stay encrypted; only the");
  out.add("802.11 headers (PM bit, TIM, PS-Poll) are used.");
  const auto labels = mappedInput.mapLabels("Back", "I'm authorized", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void ClientPowerSaveActivity::renderClients() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int w = renderer.getScreenWidth();
  const int h = renderer.getScreenHeight();
  int y = metrics.topPadding + metrics.headerHeight + 4;
  const uint64_t now = static_cast<uint64_t>(esp_timer_get_time());
  int associated = 0;
  int inPs = 0;
  for (int i = 0; i < shown.clientCount(); i++) {
    associated += shown.client(i).link == Link::ASSOCIATED;
    inPs += shown.client(i).pm == Pm::POWER_SAVE;
  }
  char status[80];
  snprintf(status, sizeof(status), "%.16s ch%u | %d assoc | %d in PS | %d seen%s", target.ssid.c_str(), target.channel,
           associated, inPs, shown.clientCount(), recording ? " | REC" : "");
  renderer.drawText(SMALL_FONT_ID, 8, y, status);
  y += renderer.getLineHeight(SMALL_FONT_ID) + 6;

  if (shown.clientCount() == 0) {
    renderer.drawCenteredText(UI_10_FONT_ID, h / 2, shown.beacons ? "Listening for clients..." : "Waiting for beacons...");
  } else {
    GUI.drawList(
        renderer, Rect{0, y, w, h - y - metrics.buttonHintsHeight}, shown.clientCount(), selected,
        [this, now](int i) -> std::string {
          const PmClient& c = shown.client(order[i]);
          char mac[18];
          fmtMac(mac, sizeof(mac), c.mac);
          char line[64];
          snprintf(line, sizeof(line), "%s  %s  %s%s", mac, linkName(c.link),
                   c.pm == Pm::POWER_SAVE ? "PS" : c.pm == Pm::ACTIVE ? "ACTIVE" : "PM ?",
                   c.pm == Pm::UNKNOWN ? "" : shown.confidence(c, now) == Confidence::kHigh ? "" : " (old)");
          return line;
        },
        [this, now](int i) -> std::string {
          const PmClient& c = shown.client(order[i]);
          char line[80];
          char aid[12] = "AID ?";
          if (c.aid) snprintf(aid, sizeof(aid), "AID %u", c.aid);
          snprintf(line, sizeof(line), "%s  ->PS %lu  ->act %lu  PS-Poll %lu  %d dBm  %lus", aid,
                   static_cast<unsigned long>(c.toPs), static_cast<unsigned long>(c.toActive),
                   static_cast<unsigned long>(c.psPolls), c.rssi,
                   static_cast<unsigned long>((now - c.lastSeenUs) / 1000000));
          return line;
        });
  }
  const auto labels = mappedInput.mapLabels("Stop", shown.clientCount() ? "Details" : "", "", "AP info");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  GUI.drawSideButtonHints(renderer, "^", "v");
}

void ClientPowerSaveActivity::renderClient() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  Lines out{renderer, metrics.topPadding + metrics.headerHeight + 6, renderer.getLineHeight(SMALL_FONT_ID) + 1};
  const uint64_t now = static_cast<uint64_t>(esp_timer_get_time());
  char buf[96];
  char mac[18];
  fmtMac(mac, sizeof(mac), focus);
  const int fi = focusIndex();
  if (fi < 0) {
    snprintf(buf, sizeof(buf), "%s: dropped from the table (32 max)", mac);
    out.add(buf);
  } else {
    const PmClient& c = shown.client(fi);
    snprintf(buf, sizeof(buf), "%s%s", mac, (c.mac[0] & 0x02) ? "  (randomized MAC)" : "");
    out.add(buf);
    if (c.link == Link::ASSOCIATED) {
      snprintf(buf, sizeof(buf), "Associated - observed: %s", evidenceName(c.evidence));
    } else if (c.link == Link::BSS) {
      snprintf(buf, sizeof(buf), "Talked to this AP, association not observed");
    } else {
      snprintf(buf, sizeof(buf), "Nearby only (broadcast probes), not linked");
    }
    out.add(buf);
    out.gap();

    if (c.pm == Pm::UNKNOWN) {
      out.add("PM mode: unknown - no frame from this client");
      out.add("to the AP heard yet (state is not guessed)");
    } else {
      snprintf(buf, sizeof(buf), "PM mode: %s  (confidence %s)", pmName(c.pm), confidenceName(shown.confidence(c, now)));
      out.add(buf);
      snprintf(buf, sizeof(buf), "  last PM bit %.1fs ago, mode seen since %.1fs ago", (now - c.lastPmUs) / 1e6,
               (now - c.pmSinceUs) / 1e6);
      out.add(buf);
    }
    snprintf(buf, sizeof(buf), "Transitions: ->PS %lu  ->active %lu", static_cast<unsigned long>(c.toPs),
             static_cast<unsigned long>(c.toActive));
    out.add(buf);
    snprintf(buf, sizeof(buf), "Frames sent: %lu (Null %lu)  PS-Poll %lu  %d dBm", static_cast<unsigned long>(c.frames),
             static_cast<unsigned long>(c.nullFrames), static_cast<unsigned long>(c.psPolls), c.rssi);
    out.add(buf);
    if (c.aid) {
      snprintf(buf, sizeof(buf), "AID %u (from %s)", c.aid,
               c.aidSource == wifipm::AidSource::ASSOC_RESP ? "assoc response" : "PS-Poll");
    } else {
      snprintf(buf, sizeof(buf), "AID unknown: TIM cannot be attributed yet");
    }
    out.add(buf);
    if (c.listenInterval) {
      snprintf(buf, sizeof(buf), "Listen interval: %u beacons (assoc request)", c.listenInterval);
      out.add(buf);
    }
    out.gap();

    out.add("AP buffering - observed:");
    if (c.aid) {
      snprintf(buf, sizeof(buf), "  TIM now: %s   beacons announcing: %lu", c.timSetSinceUs ? "SET" : "clear",
               static_cast<unsigned long>(c.timAnnouncements));
      out.add(buf);
    }
    snprintf(buf, sizeof(buf), "  AP->client data: %lu, in PS: %lu, More Data: %lu",
             static_cast<unsigned long>(c.apFrames), static_cast<unsigned long>(c.apFramesInPs),
             static_cast<unsigned long>(c.moreData));
    out.add(buf);
    if (c.lastTimToDeliveryMs) {
      snprintf(buf, sizeof(buf), "  Delivered %lu ms after first TIM beacon",
               static_cast<unsigned long>(c.lastTimToDeliveryMs));
      out.add(buf);
    }
    if (c.apFramesInPs && !c.psPolls) {
      out.add("Inferred: AP sent data while PM said PS and");
      out.add("  no PS-Poll was heard: U-APSD or a missed frame");
    }
  }
  out.gap();

  // Latest events for this client and the step markers.
  out.add("Recent:");
  int listed = 0;
  const uint32_t count = shown.eventCount();
  for (uint32_t n = count; n > 0 && listed < 7; n--) {
    Event e;
    if (!shown.event(n - 1, e)) break;
    if (e.kind != Event::MARKER && memcmp(e.mac, focus, 6) != 0) continue;
    char what[48];
    describeEvent(e, what, sizeof(what));
    snprintf(buf, sizeof(buf), "  +%lu.%lus  %s", static_cast<unsigned long>(e.tMs / 1000),
             static_cast<unsigned long>((e.tMs % 1000) / 100), what);
    out.add(buf);
    listed++;
  }
  if (!listed) out.add("  (none yet)");

  if (recording) {
    out.gap();
    snprintf(buf, sizeof(buf), "REC %s  step %lu", recordPath + strlen("/biscuit/logs/"),
             static_cast<unsigned long>(step));
    out.add(buf);
    out.add("Mark each step with Right:");
    out.add(" 1 idle, screen off  2 use the client");
    out.add(" 3 send it traffic from your other device");
    out.add(" 4 idle again, then Stop");
  } else if (fi >= 0) {
    out.gap();
    out.add("Record: Confirm (CSV in /biscuit/logs)");
  }
  const auto labels = mappedInput.mapLabels("Back", recording ? "Stop" : "Record", "", recording ? "Mark step" : "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void ClientPowerSaveActivity::renderApInfo() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  Lines out{renderer, metrics.topPadding + metrics.headerHeight + 6, renderer.getLineHeight(SMALL_FONT_ID) + 1};
  char buf[96];
  char bssid[18];
  fmtMac(bssid, sizeof(bssid), target.bssid);
  snprintf(buf, sizeof(buf), "%.24s  %s", target.ssid.c_str(), bssid);
  out.add(buf);
  snprintf(buf, sizeof(buf), "ch%u%s  beacon %u TU  DTIM %u%s", target.channel,
           target.second == WIFI_SECOND_CHAN_NONE ? "" : " HT40", shown.beaconTu, shown.dtimPeriod,
           target.phy11ax ? "  Wi-Fi 6" : "");
  out.add(buf);
  const uint16_t capture = shown.captureRatioPermille();
  if (capture == 0xFFFF) {
    snprintf(buf, sizeof(buf), "Beacons heard: %lu (capture rate not known yet)", static_cast<unsigned long>(shown.beacons));
  } else {
    snprintf(buf, sizeof(buf), "Beacons heard: %lu = %u%% of sent%s", static_cast<unsigned long>(shown.beacons),
             capture / 10, capture < 800 ? " (poor: move closer)" : "");
  }
  out.add(buf);
  out.gap();

  out.add("AP buffering - observed in beacons:");
  snprintf(buf, sizeof(buf), "  group traffic held for DTIM: %lu beacons",
           static_cast<unsigned long>(shown.groupBufferedBeacons));
  out.add(buf);
  if (shown.lastTimAidCount) {
    int len = snprintf(buf, sizeof(buf), "  TIM now: AID");
    for (int i = 0; i < shown.lastTimAidCount && i < 8 && len < static_cast<int>(sizeof(buf)) - 8; i++) {
      len += snprintf(buf + len, sizeof(buf) - len, " %u", shown.lastTimAids[i]);
    }
    if (shown.lastTimAidCount > 8) snprintf(buf + len, sizeof(buf) - len, " +%d", shown.lastTimAidCount - 8);
    out.add(buf);
    snprintf(buf, sizeof(buf), "  %u of them not matched to a client (AID unseen)", shown.unattributedTimAids);
    out.add(buf);
  } else {
    out.add("  TIM now: no unicast frames buffered");
  }
  snprintf(buf, sizeof(buf), "  PS-Polls heard: %lu", static_cast<unsigned long>(shown.psPollsTotal));
  out.add(buf);
  out.gap();

  esp_chip_info_t chip;
  esp_chip_info(&chip);
  out.add("This radio - limits:");
  snprintf(buf, sizeof(buf), "  %s rev %u.%u, 1x1, IDF %s", CONFIG_IDF_TARGET, chip.revision / 100,
           chip.revision % 100, esp_get_idf_version());
  out.add(buf);
#if CONFIG_SOC_WIFI_HE_SUPPORT
  out.add("  decodes 802.11b/g/n/ax, 1 spatial stream");
#else
  out.add("  decodes 802.11b/g/n MCS0-7 only: no Wi-Fi 6");
#endif
#if !CONFIG_SOC_WIFI_SUPPORT_5G
  out.add("  2.4 GHz only: 5/6 GHz clients are invisible");
#endif
  snprintf(buf, sizeof(buf), "  undecodable PPDUs: %lu (HE/2-stream/etc)", static_cast<unsigned long>(shown.undecodable));
  out.add(buf);
  snprintf(buf, sizeof(buf), "  monitor %s  PS-Poll filter %s  channel %s", errName(filterErr), errName(ctrlFilterErr),
           errName(channelErr));
  out.add(buf);
  if (psErr == ESP_OK) {
    snprintf(buf, sizeof(buf), "  own power save: %s; not associated, RX on",
             ownPs == WIFI_PS_NONE ? "off" : ownPs == WIFI_PS_MIN_MODEM ? "DTIM" : "listen");
  } else {
    snprintf(buf, sizeof(buf), "  own power save: unreadable (%s)", errName(psErr));
  }
  out.add(buf);
  out.add("  normal Wi-Fi is off while monitoring (one");
  out.add("  radio, fixed to this channel)");
  out.add("  not visible: ACKs (no sender), U-APSD ACs,");
  out.add("  TWT, frames lost to collisions/range");
  const auto labels = mappedInput.mapLabels("Back", "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}
