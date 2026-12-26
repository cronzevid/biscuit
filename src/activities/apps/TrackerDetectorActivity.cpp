#include "TrackerDetectorActivity.h"

#include <BLEAdvertisedDevice.h>
#include <BLEClient.h>
#include <BLEDevice.h>
#include <BLEScan.h>
#include <I18n.h>
#include <Logging.h>

#include <algorithm>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/RadioManager.h"

void TrackerDetectorActivity::onEnter() {
  Activity::onEnter();
  state = IDLE;
  monitoring = false;
  scanInitialized = false;
  devices.clear();
  scanCycleCount = 0;
  alertCount = 0;
  selectorIndex = 0;
  requestUpdate();
}

void TrackerDetectorActivity::onExit() {
  Activity::onExit();
  if (scanInitialized) {
    BLEScan* scan = BLEDevice::getScan();
    scan->stop();
    delete soundClient;  // belongs to the BLE stack being shut down
    soundClient = nullptr;
    RADIO.shutdown();
    scanInitialized = false;
  }
  monitoring = false;
}

void TrackerDetectorActivity::startMonitoring() {
  monitoring = true;
  state = MONITORING;
  scanCycleCount = 0;
  devices.clear();
  alertCount = 0;
  lastScanTime = 0;
  needsBleInit = true;
  requestUpdate();
}

void TrackerDetectorActivity::stopMonitoring() {
  if (scanInitialized) {
    BLEScan* scan = BLEDevice::getScan();
    scan->stop();
    delete soundClient;  // belongs to the BLE stack being shut down
    soundClient = nullptr;
    RADIO.shutdown();
    scanInitialized = false;
  }
  monitoring = false;
  state = IDLE;
  requestUpdate();
}

void TrackerDetectorActivity::runScan() {
  if (!scanInitialized) return;
  BLEScan* scan = BLEDevice::getScan();
  scan->setActiveScan(true);
  scan->setInterval(100);
  scan->setWindow(99);
  scan->stop();  // clearResults() must not race the NimBLE host task filling the map
  scan->clearResults();
  scan->start(0, nullptr, true);  // non-blocking
  lastScanTime = millis();
}

void TrackerDetectorActivity::processScanResults() {
  BLEScan* scan = BLEDevice::getScan();
  // The NimBLE host task inserts into the result map while a scan runs; read it stopped.
  scan->stop();
  BLEScanResults* results = scan->getResults();
  if (!results) return;

  RenderLock lock;  // devices/scanCycleCount are read by render()
  for (int i = 0; i < results->getCount(); i++) {
    BLEAdvertisedDevice dev = results->getDevice(i);
    std::string mac = dev.getAddress().toString().c_str();

    TrackerType type = UNKNOWN_TRACKER;
    if (dev.haveManufacturerData()) {
      String mfRaw = dev.getManufacturerData();
      std::string svcStr = dev.haveServiceUUID() ? std::string(dev.getServiceUUID().toString().c_str()) : "";
      type = identifyTracker(
          reinterpret_cast<const uint8_t*>(mfRaw.c_str()), mfRaw.length(), svcStr);
    } else if (dev.haveServiceUUID()) {
      // Some trackers only advertise via service UUID
      type = identifyTracker(nullptr, 0, std::string(dev.getServiceUUID().toString().c_str()));
    }

    if (type == UNKNOWN_TRACKER) continue;

    auto it = std::find_if(devices.begin(), devices.end(),
                           [&mac](const TrackedDevice& d) { return d.mac == mac; });

    if (it != devices.end()) {
      it->rssi = dev.getRSSI();
      it->lastSeen = millis();
      if (it->seenCount < UINT8_MAX) it->seenCount++;
    } else if (static_cast<int>(devices.size()) < MAX_TRACKED) {
      devices.push_back({mac, type, static_cast<int8_t>(dev.getRSSI()), 1, millis(), millis(), false,
                         dev.getAddressType()});
    }
  }

  scanCycleCount++;
  lock.unlock();
  scan->clearResults();
  scan->start(0, nullptr, true);
}

void TrackerDetectorActivity::checkForFollowers() {
  RenderLock lock;  // alertCount/devices.flagged/state are read by render()
  alertCount = 0;
  for (auto& dev : devices) {
    unsigned long duration = dev.lastSeen - dev.firstSeen;
    if (dev.seenCount >= FOLLOW_THRESHOLD && duration >= FOLLOW_TIME_MS) {
      dev.flagged = true;
      alertCount++;
    }
  }
  if (alertCount > 0 && state != ALERT) {
    state = ALERT;
  }
}

void TrackerDetectorActivity::pruneStale() {
  const unsigned long now = millis();
  RenderLock lock;  // devices/selectorIndex are read by render()
  devices.erase(
      std::remove_if(devices.begin(), devices.end(),
                     [now](const TrackedDevice& d) { return (now - d.lastSeen) > STALE_TIMEOUT_MS; }),
      devices.end());
  const int devCount = static_cast<int>(devices.size());
  if (selectorIndex >= devCount) selectorIndex = devCount > 0 ? devCount - 1 : 0;
}

TrackerDetectorActivity::TrackerType TrackerDetectorActivity::identifyTracker(
    const uint8_t* mfData, size_t mfLen, const std::string& svcUuids) {
  if (mfData && mfLen >= 2) {
    uint16_t companyId = mfData[0] | (mfData[1] << 8);

    // Apple (0x004C) — AirTag and Find My
    if (companyId == 0x004C && mfLen >= 4) {
      uint8_t advType = mfData[2];
      if (advType == 0x12 && mfLen >= 5 && mfData[3] == 0x19) {
        return APPLE_AIRTAG;
      }
      if (advType == 0x12) {
        return APPLE_FINDMY;
      }
    }

    // Samsung (0x0075) — SmartTag
    if (companyId == 0x0075) {
      return SAMSUNG_SMARTTAG;
    }
  }

  // Tile — service UUID contains "feed"
  if (svcUuids.find("feed") != std::string::npos || svcUuids.find("FEED") != std::string::npos) {
    return TILE;
  }

  // Google Find My Device — Fast Pair service 0xFE2C
  if (svcUuids.find("fe2c") != std::string::npos || svcUuids.find("FE2C") != std::string::npos) {
    return GOOGLE_FINDER;
  }

  return UNKNOWN_TRACKER;
}

const char* TrackerDetectorActivity::trackerTypeName(TrackerType type) {
  switch (type) {
    case APPLE_AIRTAG:     return "AirTag";
    case APPLE_FINDMY:     return "Find My";
    case SAMSUNG_SMARTTAG: return "SmartTag";
    case TILE:             return "Tile";
    case GOOGLE_FINDER:    return "Google";
    default:               return "Unknown";
  }
}

void TrackerDetectorActivity::playSound(const int deviceIndex) {
  if (deviceIndex < 0 || deviceIndex >= static_cast<int>(devices.size()) || !scanInitialized) return;
  const TrackedDevice target = devices[deviceIndex];
  snprintf(soundMsg, sizeof(soundMsg), "Connecting to %s...", trackerTypeName(target.type));
  soundMsgUntil = millis() + 60000;
  requestUpdate();

  BLEDevice::getScan()->stop();  // the radio cannot scan and connect at once
  if (!soundClient) soundClient = BLEDevice::createClient();
  struct Request {
    const char* service;
    const char* characteristic;
    uint8_t command[3];
    size_t length;
  };
  static const Request REQUESTS[] = {
      // DULT (IETF unwanted-tracking standard), Apple Find My network, legacy AirTag.
      {"15190001-12f4-c226-88ed-2ac5579f2a85", "8e0c0001-1d68-fb92-bf61-48377421680e", {0x00, 0x03}, 2},
      {"0000fd44-0000-1000-8000-00805f9b34fb", "4f860003-943b-49ef-bed4-2f730304427a", {0x01, 0x00, 0x03}, 3},
      {"7dfc9000-7d1c-4951-86aa-8d9728f8d66c", "7dfc9001-7d1c-4951-86aa-8d9728f8d66c", {0xAF}, 1},
  };
  const char* result = "No response (tracker near its owner?)";
  BLEAddress address(String(target.mac.c_str()), target.addrType);
  if (!soundClient->connect(address, target.addrType, 10000)) {
    result = "Could not connect";
  } else {
    for (const Request& r : REQUESTS) {
      BLERemoteService* service = soundClient->getService(r.service);
      BLERemoteCharacteristic* ch = service ? service->getCharacteristic(r.characteristic) : nullptr;
      if (!ch || !ch->canWrite()) continue;
      // The trackers answer on indications/notifications; subscribe as they expect.
      if (ch->canIndicate()) {
        ch->subscribe(false, nullptr, true);
      } else if (ch->canNotify()) {
        ch->subscribe(true, nullptr, true);
      }
      if (ch->writeValue(const_cast<uint8_t*>(r.command), r.length, true)) {
        result = "Sound requested: listen for it";
        delay(1500);  // let the tracker act before we drop the link
        break;
      }
    }
    soundClient->disconnect();
  }
  snprintf(soundMsg, sizeof(soundMsg), "%s", result);
  soundMsgUntil = millis() + 4000;
  BLEDevice::getScan()->clearResults();
  BLEDevice::getScan()->start(0, nullptr, true);
  requestUpdate();
}

void TrackerDetectorActivity::loop() {
  switch (state) {
    case IDLE:
      if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
        startMonitoring();
      }
      if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
        finish();
      }
      break;

    case MONITORING: {
      if (needsBleInit) {
        if (millis() - lastSpinnerUpdate >= 600) {
          lastSpinnerUpdate = millis();
          spinnerFrame = (spinnerFrame + 1) % 3;
          requestUpdate();
        }
        needsBleInit = false;
        RADIO.ensureBle();
        scanInitialized = true;
        runScan();
        requestUpdate();
        return;
      }

      // Collect results every 2 s: each pass stops and restarts the scan.
      if (millis() - lastProcessTime >= PROCESS_INTERVAL_MS) {
        processScanResults();
        lastProcessTime = millis();
      }

      // Periodic: trigger new scan, check followers, prune stale
      if (millis() - lastScanTime >= SCAN_INTERVAL_MS || lastScanTime == 0) {
        runScan();
        checkForFollowers();
        pruneStale();
        requestUpdate();
      }

      // Navigation through device list
      const int devCount = static_cast<int>(devices.size());
      buttonNavigator.onNext([this, devCount] {
        if (devCount > 0) {
          selectorIndex = ButtonNavigator::nextIndex(selectorIndex, devCount);
          requestUpdate();
        }
      });
      buttonNavigator.onPrevious([this, devCount] {
        if (devCount > 0) {
          selectorIndex = ButtonNavigator::previousIndex(selectorIndex, devCount);
          requestUpdate();
        }
      });

      if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) && devCount > 0) {
        playSound(selectorIndex);
      }
      if (soundMsgUntil && millis() >= soundMsgUntil) {
        soundMsgUntil = 0;
        requestUpdate();
      }
      if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
        stopMonitoring();
      }
      break;
    }

    case ALERT: {
      // Keep draining scan results: the continuous scan's result map grows otherwise.
      if (millis() - lastProcessTime >= PROCESS_INTERVAL_MS) {
        processScanResults();
        lastProcessTime = millis();
      }
      if (mappedInput.wasReleased(MappedInputManager::Button::Right)) {
        int seen = 0;
        for (int i = 0; i < static_cast<int>(devices.size()); i++) {
          if (devices[i].flagged && seen++ == selectorIndex) {
            playSound(i);
            break;
          }
        }
      }
      if (soundMsgUntil && millis() >= soundMsgUntil) {
        soundMsgUntil = 0;
        requestUpdate();
      }
      const int devCount = static_cast<int>(devices.size());
      buttonNavigator.onNext([this, devCount] {
        if (devCount > 0) {
          selectorIndex = ButtonNavigator::nextIndex(selectorIndex, devCount);
          requestUpdate();
        }
      });
      buttonNavigator.onPrevious([this, devCount] {
        if (devCount > 0) {
          selectorIndex = ButtonNavigator::previousIndex(selectorIndex, devCount);
          requestUpdate();
        }
      });

      if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
        // Acknowledge alert, return to monitoring
        state = MONITORING;
        requestUpdate();
      }
      if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
        stopMonitoring();
      }
      break;
    }
  }
}

void TrackerDetectorActivity::render(RenderLock&&) {
  renderer.clearScreen();
  switch (state) {
    case IDLE:       renderIdle();       break;
    case MONITORING: renderMonitoring(); break;
    case ALERT:      renderAlert();      break;
  }
  renderer.displayBuffer();
}

void TrackerDetectorActivity::renderIdle() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();

  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight},
                 "Tracker Detector");

  const int contentTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int centerY = contentTop + (pageHeight - contentTop - metrics.buttonHintsHeight) / 2;

  renderer.drawCenteredText(UI_10_FONT_ID, centerY - 40,
                            "Scans for nearby BLE trackers");
  renderer.drawCenteredText(UI_10_FONT_ID, centerY - 10,
                            "(AirTag, SmartTag, Tile, Google)");
  renderer.drawCenteredText(UI_10_FONT_ID, centerY + 20,
                            "and alerts if one follows you.");
  renderer.drawCenteredText(SMALL_FONT_ID, centerY + 60,
                            "Press Confirm to start monitoring.");

  const auto labels = mappedInput.mapLabels(tr(STR_EXIT), tr(STR_START), "^", "v");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void TrackerDetectorActivity::renderMonitoring() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();

  if (needsBleInit) {
    GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight},
                   "Tracker Detector");
    GUI.drawSpinner(renderer, pageWidth / 2, pageHeight / 2, "STARTING...", spinnerFrame);
    return;
  }

  char subtitle[64];
  unsigned long elapsed = millis() / 60000;  // minutes since boot
  snprintf(subtitle, sizeof(subtitle), "Cycle %u | %d trackers | %lum",
           scanCycleCount, static_cast<int>(devices.size()), elapsed);

  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight},
                 "Monitoring", subtitle);

  const int contentTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int contentHeight = pageHeight - contentTop - metrics.buttonHintsHeight - metrics.verticalSpacing;

  if (devices.empty()) {
    renderer.drawCenteredText(UI_10_FONT_ID, contentTop + contentHeight / 2,
                              "No trackers detected yet...");
  } else {
    GUI.drawList(
        renderer, Rect{0, contentTop, pageWidth, contentHeight},
        static_cast<int>(devices.size()), selectorIndex,
        [this](int index) -> std::string {
          char buf[48];
          snprintf(buf, sizeof(buf), "%s  [%s]",
                   trackerTypeName(devices[index].type),
                   devices[index].flagged ? "ALERT" : "OK");
          return buf;
        },
        [this](int index) -> std::string {
          char buf[64];
          snprintf(buf, sizeof(buf), "%s  %ddBm  seen:%d",
                   devices[index].mac.c_str(),
                   static_cast<int>(devices[index].rssi),
                   static_cast<int>(devices[index].seenCount));
          return buf;
        });
  }

  // Status line: next scan countdown
  unsigned long sinceLastScan = millis() - lastScanTime;
  char statusBuf[32];
  if (sinceLastScan < SCAN_INTERVAL_MS) {
    unsigned long nextIn = (SCAN_INTERVAL_MS - sinceLastScan) / 1000;
    snprintf(statusBuf, sizeof(statusBuf), "Next scan in %lus", nextIn);
  } else {
    snprintf(statusBuf, sizeof(statusBuf), "Scanning...");
  }
  renderer.drawText(SMALL_FONT_ID, 16, pageHeight - metrics.buttonHintsHeight - 20, statusBuf);

  if (soundMsgUntil && millis() < soundMsgUntil) GUI.drawPopup(renderer, soundMsg);
  const auto labels = mappedInput.mapLabels(tr(STR_STOP), devices.empty() ? "" : "Sound", "^", "v");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void TrackerDetectorActivity::renderAlert() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();

  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight},
                 "Tracker Alert!");

  const int contentTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;

  // Draw alert box
  renderer.fillRect(16, contentTop, pageWidth - 32, 30, true);
  char alertBuf[48];
  snprintf(alertBuf, sizeof(alertBuf), " %d tracker(s) may be following you!", alertCount);
  renderer.drawText(UI_10_FONT_ID, 24, contentTop + 6, alertBuf, false);

  const int listTop = contentTop + 40;
  const int contentHeight = pageHeight - listTop - metrics.buttonHintsHeight - metrics.verticalSpacing;

  // Show flagged devices
  std::vector<int> flaggedIndices;
  for (int i = 0; i < static_cast<int>(devices.size()); i++) {
    if (devices[i].flagged) flaggedIndices.push_back(i);
  }

  if (!flaggedIndices.empty()) {
    GUI.drawList(
        renderer, Rect{0, listTop, pageWidth, contentHeight},
        static_cast<int>(flaggedIndices.size()), selectorIndex,
        [this, &flaggedIndices](int index) -> std::string {
          int di = flaggedIndices[index];
          char buf[48];
          snprintf(buf, sizeof(buf), "%s  %s",
                   trackerTypeName(devices[di].type),
                   devices[di].mac.c_str());
          return buf;
        },
        [this, &flaggedIndices](int index) -> std::string {
          int di = flaggedIndices[index];
          char buf[64];
          unsigned long mins = (devices[di].lastSeen - devices[di].firstSeen) / 60000;
          snprintf(buf, sizeof(buf), "Seen %d times over %lum  %ddBm",
                   static_cast<int>(devices[di].seenCount), mins,
                   static_cast<int>(devices[di].rssi));
          return buf;
        });
  }

  if (soundMsgUntil && millis() < soundMsgUntil) GUI.drawPopup(renderer, soundMsg);
  const auto labels = mappedInput.mapLabels(tr(STR_STOP), tr(STR_CONFIRM), "", "Sound");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}
