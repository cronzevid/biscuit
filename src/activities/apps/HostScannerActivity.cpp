#include "HostScannerActivity.h"

#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <esp_netif.h>
#include <esp_netif_net_stack.h>
#include <lwip/etharp.h>

#include <algorithm>
#include <cstring>

#include <string>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/RadioManager.h"

constexpr uint16_t HostScannerActivity::COMMON_PORTS[];

std::string HostScannerActivity::ipToString(uint32_t ip) const {
  char buf[16];
  snprintf(buf, sizeof(buf), "%d.%d.%d.%d", ip & 0xFF, (ip >> 8) & 0xFF, (ip >> 16) & 0xFF, (ip >> 24) & 0xFF);
  return buf;
}

void HostScannerActivity::onEnter() {
  Activity::onEnter();
  state = CHECKING_WIFI;
  hosts.clear();
  selectorIndex = 0;
  scanProgress = 0;
  selectedHost = -1;

  if (WiFi.isConnected()) {
    RADIO.ensureWifi();  // Sync RadioManager state with actual radio
    startHostScan();
  }
  requestUpdate();
}

void HostScannerActivity::onExit() {
  Activity::onExit();
  RADIO.shutdown();
}

void HostScannerActivity::startHostScan() {
  state = SCANNING_HOSTS;
  {
    RenderLock lock;  // hosts is read by render()
    hosts.clear();
  }
  scanProgress = 0;
  arpPending = false;

  uint32_t localIp = WiFi.localIP();
  uint32_t mask = WiFi.subnetMask();
  uint32_t network = localIp & mask;
  // IPAddress keeps network byte order in a little-endian uint32_t, so the host part is the
  // high byte; swap to count host addresses (a /24 gives 254).
  const uint32_t hostCount = __builtin_bswap32(~mask);
  scanTotal = hostCount > 255 ? 254 : static_cast<int>(hostCount) - 1;
  if (scanTotal < 0) scanTotal = 0;
}

namespace {
struct ArpBatch {
  uint32_t network;
  int first;
  int count;
};
struct ArpRead {
  uint32_t network;
  uint32_t mask;
  uint32_t ips[ARP_TABLE_SIZE];
  uint8_t macs[ARP_TABLE_SIZE][6];
  int found;
};
struct netif* staNetif() {
  esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  return sta ? static_cast<struct netif*>(esp_netif_get_netif_impl(sta)) : nullptr;
}
// Both run in the lwIP thread (esp_netif_tcpip_exec), as lwIP's ARP API requires.
esp_err_t sendArpBatch(void* ctx) {
  const auto* batch = static_cast<const ArpBatch*>(ctx);
  struct netif* nif = staNetif();
  if (!nif) return ESP_FAIL;
  for (int i = 0; i < batch->count; i++) {
    ip4_addr_t ip;
    ip.addr = batch->network | __builtin_bswap32(static_cast<uint32_t>(batch->first + i));
    etharp_request(nif, &ip);
  }
  return ESP_OK;
}
esp_err_t readArpTable(void* ctx) {
  auto* read = static_cast<ArpRead*>(ctx);
  read->found = 0;
  for (size_t i = 0; i < ARP_TABLE_SIZE; i++) {
    ip4_addr_t* ip = nullptr;
    struct netif* nif = nullptr;
    struct eth_addr* eth = nullptr;
    if (!etharp_get_entry(i, &ip, &nif, &eth) || !ip || !eth) continue;
    if ((ip->addr & read->mask) != read->network) continue;
    read->ips[read->found] = ip->addr;
    memcpy(read->macs[read->found], eth->addr, 6);
    read->found++;
  }
  return ESP_OK;
}
}  // namespace

void HostScannerActivity::collectArpReplies() {
  ArpRead read{};
  read.mask = WiFi.subnetMask();
  read.network = static_cast<uint32_t>(WiFi.localIP()) & read.mask;
  if (esp_netif_tcpip_exec(readArpTable, &read) != ESP_OK) return;
  const uint32_t own = WiFi.localIP();
  bool added = false;
  for (int i = 0; i < read.found; i++) {
    if (read.ips[i] == own) continue;
    bool known = false;
    for (const auto& h : hosts) known |= h.ip == read.ips[i];
    if (known) continue;
    Host host;
    host.ip = read.ips[i];
    memcpy(host.mac, read.macs[i], 6);
    RenderLock lock;  // hosts is read by render()
    hosts.push_back(host);
    added = true;
  }
  if (added) {
    RenderLock lock;
    // Keep the list in address order (host part is the high byte).
    std::sort(hosts.begin(), hosts.end(),
              [](const Host& a, const Host& b) { return __builtin_bswap32(a.ip) < __builtin_bswap32(b.ip); });
  }
}

// ARP finds every device on the subnet, including ones with no open TCP port
// (the old TCP:80 probe missed phones, printers and most IoT gear).
void HostScannerActivity::scanNextHost() {
  if (arpPending) {
    if (millis() - arpSentMs < ARP_WAIT_MS) return;
    collectArpReplies();
    arpPending = false;
    requestUpdate();
    return;
  }
  if (scanProgress >= scanTotal) {
    state = HOST_LIST;
    requestUpdate();
    return;
  }
  ArpBatch batch;
  batch.network = static_cast<uint32_t>(WiFi.localIP()) & static_cast<uint32_t>(WiFi.subnetMask());
  batch.first = scanProgress + 1;
  batch.count = std::min(ARP_BATCH, scanTotal - scanProgress);
  if (esp_netif_tcpip_exec(sendArpBatch, &batch) != ESP_OK) {
    state = HOST_LIST;
    requestUpdate();
    return;
  }
  scanProgress += batch.count;
  arpSentMs = millis();
  arpPending = true;
}

void HostScannerActivity::startPortScan(int hostIndex, const bool full) {
  fullPortScan = full;
  selectedHost = hostIndex;
  portScanProgress = 0;
  {
    RenderLock lock;  // hosts[].openPorts is read by render()
    hosts[hostIndex].openPorts.clear();
  }
  state = PORT_SCANNING;
}

void HostScannerActivity::scanNextPort() {
  if (portScanProgress >= portTotal()) {
    state = PORT_RESULTS;
    requestUpdate();
    return;
  }

  const uint16_t port = fullPortScan ? static_cast<uint16_t>(portScanProgress + 1) : COMMON_PORTS[portScanProgress];
  portScanProgress++;

  WiFiClient client;
  IPAddress addr(hosts[selectedHost].ip);

  if (client.connect(addr, port, fullPortScan ? 300 : 1000)) {
    client.stop();
    RenderLock lock;  // hosts[].openPorts is read by render()
    hosts[selectedHost].openPorts.push_back(port);
  }

  if (!fullPortScan || portScanProgress % 16 == 0) requestUpdate();
}

void HostScannerActivity::saveToCsv() {
  Storage.mkdir("/biscuit");
  Storage.mkdir("/biscuit/scans");
  char filename[64];
  snprintf(filename, sizeof(filename), "/biscuit/scans/hostscan_%lu.csv", millis());

  String csv = "IP,MAC,Open Ports\n";
  for (const auto& host : hosts) {
    char mac[19];
    snprintf(mac, sizeof(mac), ",%02X:%02X:%02X:%02X:%02X:%02X", host.mac[0], host.mac[1], host.mac[2], host.mac[3],
             host.mac[4], host.mac[5]);
    csv += ipToString(host.ip).c_str();
    csv += mac;
    csv += ",";
    for (size_t i = 0; i < host.openPorts.size(); i++) {
      if (i > 0) csv += ";";
      csv += String(host.openPorts[i]);
    }
    csv += "\n";
  }
  Storage.writeFile(filename, csv);
  LOG_DBG("HSCAN", "Saved to %s", filename);
}

void HostScannerActivity::loop() {
  if (state == CHECKING_WIFI) {
    if (!WiFi.isConnected()) {
      if (mappedInput.wasReleased(MappedInputManager::Button::Back)) finish();
    } else {
      startHostScan();
    }
    return;
  }

  if (state == SCANNING_HOSTS) {
    scanNextHost();
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      state = HOST_LIST;
      requestUpdate();
    }
    return;
  }

  if (state == PORT_SCANNING) {
    scanNextPort();
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      state = HOST_LIST;
      requestUpdate();
    }
    return;
  }

  if (state == PORT_RESULTS) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      state = HOST_LIST;
      requestUpdate();
    }
    return;
  }

  // HOST_LIST
  const int count = static_cast<int>(hosts.size());

  buttonNavigator.onNext([this, count] {
    if (count > 0) {
      selectorIndex = ButtonNavigator::nextIndex(selectorIndex, count);
      requestUpdate();
    }
  });

  buttonNavigator.onPrevious([this, count] {
    if (count > 0) {
      selectorIndex = ButtonNavigator::previousIndex(selectorIndex, count);
      requestUpdate();
    }
  });

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (mappedInput.getHeldTime() >= 500) {
      if (!hosts.empty()) startPortScan(selectorIndex, /*full=*/true);
    } else if (!hosts.empty()) {
      startPortScan(selectorIndex);
    }
    requestUpdate();
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Right) && !hosts.empty()) {
    saveToCsv();
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    finish();
  }
}

void HostScannerActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();

  renderer.clearScreen();

  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_HOST_SCANNER));

  if (state == CHECKING_WIFI) {
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2, tr(STR_NOT_CONNECTED));
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    renderer.displayBuffer();
    return;
  }

  if (state == SCANNING_HOSTS) {
    std::string progress = tr(STR_SCANNING_HOSTS) + std::string(" ") + std::to_string(scanProgress) + "/" +
                           std::to_string(scanTotal);
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2 - 20, progress.c_str());
    std::string found = std::to_string(hosts.size()) + " hosts found";
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2 + 20, found.c_str());
    renderer.displayBuffer();
    return;
  }

  if (state == PORT_SCANNING) {
    std::string ip = ipToString(hosts[selectedHost].ip);
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2 - 40, ip.c_str(), true, EpdFontFamily::BOLD);
    std::string progress =
        "Port " + std::to_string(portScanProgress) + "/" + std::to_string(portTotal());
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2, progress.c_str());
    std::string open = std::to_string(hosts[selectedHost].openPorts.size()) + " open";
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2 + 40, open.c_str());
    renderer.displayBuffer();
    return;
  }

  if (state == PORT_RESULTS && selectedHost >= 0) {
    const auto& host = hosts[selectedHost];
    int y = metrics.topPadding + metrics.headerHeight + 30;
    const int leftPad = metrics.contentSidePadding;

    renderer.drawText(UI_10_FONT_ID, leftPad, y, ipToString(host.ip).c_str(), true, EpdFontFamily::BOLD);
    y += 40;

    renderer.drawText(SMALL_FONT_ID, leftPad, y, tr(STR_OPEN_PORTS), true, EpdFontFamily::BOLD);
    y += 25;

    if (host.openPorts.empty()) {
      renderer.drawText(UI_10_FONT_ID, leftPad, y, "None");
    } else {
      for (uint16_t port : host.openPorts) {
        renderer.drawText(UI_10_FONT_ID, leftPad, y, std::to_string(port).c_str());
        y += 25;
      }
    }

    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    renderer.displayBuffer();
    return;
  }

  // HOST_LIST
  const int contentTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int contentHeight = pageHeight - contentTop - metrics.buttonHintsHeight - metrics.verticalSpacing;

  if (hosts.empty()) {
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2, tr(STR_NO_HOSTS));
  } else {
    GUI.drawList(
        renderer, Rect{0, contentTop, pageWidth, contentHeight}, static_cast<int>(hosts.size()), selectorIndex,
        [this](int i) -> std::string { return ipToString(hosts[i].ip); },
        [this](int i) -> std::string {
          const uint8_t* m = hosts[i].mac;
          char mac[18];
          snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
          return mac;
        });
  }

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "Ports (hold: 1-1024)", "", hosts.empty() ? "" : "Save");
  GUI.drawButtonHints(renderer, labels.btn1, "Hold: CSV", labels.btn3, labels.btn4);
  renderer.displayBuffer();
}
