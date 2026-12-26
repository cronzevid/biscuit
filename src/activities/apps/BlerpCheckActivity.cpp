#include "BlerpCheckActivity.h"

#include <BLEClient.h>
#include <BLEDevice.h>
#include <BLESecurity.h>
#include <GfxRenderer.h>
#include <host/ble_gap.h>

#include <algorithm>
#include <cstdio>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/RadioManager.h"

namespace {
constexpr uint32_t CONNECT_TIMEOUT_MS = 8000;
constexpr uint32_t OBSERVE_TIMEOUT_MS = 7000;
}  // namespace

void BlerpCheckActivity::onEnter() {
  Activity::onEnter();
  state = SCANNING;
  devices.clear();
  selected = 0;
  requestUpdate();
  scan();
}

void BlerpCheckActivity::onExit() {
  if (radioUp) {
    BLEDevice::getScan()->stop();
    BLEDevice::getScan()->clearResults();
    BLESecurity::resetSecurity();
    RADIO.shutdown();
    radioUp = false;
  }
  Activity::onExit();
}

void BlerpCheckActivity::scan() {
  if (!RADIO.ensureBle()) return;
  radioUp = true;
  BLEScan* scan = BLEDevice::getScan();
  scan->setActiveScan(true);  // names help the owner recognise their device
  scan->clearResults();
  BLEScanResults* results = scan->start(5, false);
  std::vector<Device> found;
  for (int i = 0; results && i < results->getCount(); i++) {
    BLEAdvertisedDevice d = results->getDevice(i);
    found.push_back({d.getAddress().toString().c_str(), d.getAddressType(), d.getName().c_str(),
                     static_cast<int8_t>(d.getRSSI())});
  }
  scan->clearResults();
  std::sort(found.begin(), found.end(), [](const Device& a, const Device& b) { return a.rssi > b.rssi; });
  RenderLock lock;
  devices = std::move(found);
  state = PICK;
  requestUpdate();
}

void BlerpCheckActivity::probe(const Device& device) {
  probed = device;
  facts = {};
  {
    RenderLock lock;
    state = PROBING;
  }
  requestUpdate();

  // Act as a total stranger: no bonding, no MITM, legacy pairing only, no I/O. If the target
  // still pairs/encrypts with us, it accepts unauthenticated re-pairing (and a downgrade).
  BLESecurity::setAuthenticationMode(false, false, false);
  BLESecurity::setCapability(ESP_IO_CAP_NONE);

  BLEClient* client = BLEDevice::createClient();
  BLEAddress address(String(device.address.c_str()), device.addressType);
  facts.connected = client->connect(address, device.addressType, CONNECT_TIMEOUT_MS);
  if (facts.connected) {
    const uint16_t handle = client->getConnId();
    const int rc = ble_gap_security_initiate(handle);
    const unsigned long start = millis();
    while (true) {
      ble_gap_conn_desc desc;
      if (ble_gap_conn_find(handle, &desc) == 0 && desc.sec_state.encrypted) {
        facts.encrypted = true;
        facts.authenticated = desc.sec_state.authenticated != 0;
        facts.key_size = static_cast<uint8_t>(desc.sec_state.key_size);
        break;
      }
      if (rc != 0 || !client->isConnected()) {
        facts.peer_rejected = true;
        break;
      }
      if (millis() - start > OBSERVE_TIMEOUT_MS) {
        facts.timed_out = true;
        break;
      }
      delay(250);
    }
    if (client->isConnected()) client->disconnect();
  }
  delete client;
  BLESecurity::resetSecurity();

  RenderLock lock;
  conclusion = marauder::blerpConclude(facts);
  state = RESULT;
  requestUpdate();
}

void BlerpCheckActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    if (state == RESULT) {
      state = PICK;
      requestUpdate();
    } else {
      finish();
    }
    return;
  }
  if (state == PICK) {
    const int count = static_cast<int>(devices.size());
    buttonNavigator.onNext([this, count] {
      if (count) selected = ButtonNavigator::nextIndex(selected, count);
      requestUpdate();
    });
    buttonNavigator.onPrevious([this, count] {
      if (count) selected = ButtonNavigator::previousIndex(selected, count);
      requestUpdate();
    });
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      if (count) {
        probe(devices[selected]);
      } else {
        state = SCANNING;
        requestUpdate();
        scan();
      }
    }
  } else if (state == RESULT && mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    state = SCANNING;
    requestUpdate();
    scan();
  }
}

void BlerpCheckActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int w = renderer.getScreenWidth();
  const int h = renderer.getScreenHeight();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, w, metrics.headerHeight}, "BLE Re-pair Check");
  int y = metrics.topPadding + metrics.headerHeight + 6;

  if (state == SCANNING) {
    renderer.drawCenteredText(UI_10_FONT_ID, h / 2, "Scanning for 5 s...");
  } else if (state == PICK) {
    renderer.drawText(SMALL_FONT_ID, 8, y, "Test only devices you own.");
    y += renderer.getLineHeight(SMALL_FONT_ID) + 4;
    if (devices.empty()) {
      renderer.drawCenteredText(UI_10_FONT_ID, h / 2, "No devices found");
    } else {
      GUI.drawList(
          renderer, Rect{0, y, w, h - y - metrics.buttonHintsHeight}, static_cast<int>(devices.size()), selected,
          [this](int i) -> std::string { return devices[i].name.empty() ? devices[i].address : devices[i].name; },
          [this](int i) -> std::string {
            return devices[i].address + "  " + std::to_string(devices[i].rssi) + " dBm";
          });
    }
  } else if (state == PROBING) {
    renderer.drawCenteredText(UI_10_FONT_ID, h / 2 - 20, probed.name.empty() ? probed.address.c_str() : probed.name.c_str(),
                              true, EpdFontFamily::BOLD);
    renderer.drawCenteredText(SMALL_FONT_ID, h / 2 + 10, "Connecting as a stranger, asking for security...");
  } else {
    renderer.drawCenteredText(UI_10_FONT_ID, y + 20, probed.name.empty() ? probed.address.c_str() : probed.name.c_str(),
                              true, EpdFontFamily::BOLD);
    const char* verdict = conclusion.verdict == marauder::BlerpVerdict::RED     ? "VULNERABLE"
                          : conclusion.verdict == marauder::BlerpVerdict::AMBER ? "Pairs on confirmation"
                          : conclusion.verdict == marauder::BlerpVerdict::GREEN ? "Not vulnerable"
                                                                                : "Could not test";
    renderer.drawCenteredText(UI_12_FONT_ID, h / 2 - 30, verdict, true, EpdFontFamily::BOLD);
    renderer.drawCenteredText(SMALL_FONT_ID, h / 2 + 10, conclusion.reason.c_str());
    if (conclusion.verdict == marauder::BlerpVerdict::RED) {
      renderer.drawCenteredText(SMALL_FONT_ID, h / 2 + 40, "A stranger could pair with it: update it or unpair unused hosts");
    }
  }
  const char* confirm = state == PICK ? (devices.empty() ? "Rescan" : "Test") : state == RESULT ? "Rescan" : "";
  const auto labels = mappedInput.mapLabels("Back", confirm, "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  if (state == PICK) GUI.drawSideButtonHints(renderer, "^", "v");
  renderer.displayBuffer();
}
