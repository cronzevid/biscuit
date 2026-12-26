#include "RadioManager.h"

#include <BLEDevice.h>
#include <Logging.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_mac.h>
#include <esp_wifi.h>

#include <cstring>

// The radios are also switched by code that bypasses this class (WifiSelectionActivity calls
// WiFi.mode() directly), so every decision reads the real radio state, not a cached enum.
RadioManager::RadioState RadioManager::getState() const {
  if (BLEDevice::getInitialized()) return RadioState::BLE;
  if (WiFi.getMode() != WIFI_MODE_NULL) return RadioState::WIFI;
  return RadioState::OFF;
}

bool RadioManager::ensureWifi() {
  if (silenced) {
    LOG_INF("RADIO", "RF silence: WiFi refused");
    return false;
  }
  if (BLEDevice::getInitialized()) deinitBle();
  if (WiFi.getMode() & WIFI_MODE_STA) return true;  // AP-only (left by another app) switches to STA

  if (!WiFi.mode(WIFI_STA)) {
    LOG_ERR("RADIO", "WiFi start failed, heap: %d", ESP.getFreeHeap());
    return false;
  }
  applyIdentity();
  LOG_DBG("RADIO", "Switched to WiFi mode, heap: %d", ESP.getFreeHeap());
  return true;
}

bool RadioManager::ensureBle() {
  if (silenced) {
    LOG_INF("RADIO", "RF silence: BLE refused");
    return false;
  }
  if (WiFi.getMode() != WIFI_MODE_NULL) deinitWifi();
  if (BLEDevice::getInitialized()) return true;

  if (!BLEDevice::init("biscuit")) {
    LOG_ERR("RADIO", "BLE init failed, heap: %d", ESP.getFreeHeap());
    return false;
  }
  LOG_DBG("RADIO", "Switched to BLE mode, heap: %d", ESP.getFreeHeap());
  return true;
}

void RadioManager::setMacOverride(const uint8_t* mac) {
  hasMacOverride = mac != nullptr;
  if (mac) memcpy(overrideMac, mac, 6);
  if (WiFi.getMode() & WIFI_MODE_STA) applyIdentity();
}

bool RadioManager::macOverride(uint8_t out[6]) const {
  if (hasMacOverride) memcpy(out, overrideMac, 6);
  return hasMacOverride;
}

void RadioManager::applyIdentity() {
  uint8_t mac[6];
  if (hasMacOverride) {
    memcpy(mac, overrideMac, 6);
  } else {
    esp_read_mac(mac, ESP_MAC_WIFI_STA);  // undo an earlier override
  }
  if (esp_wifi_set_mac(WIFI_IF_STA, mac) != ESP_OK) LOG_ERR("RADIO", "Cannot set MAC");
  if (txPower) esp_wifi_set_max_tx_power(txPower);
}

void RadioManager::shutdown() {
  if (WiFi.getMode() != WIFI_MODE_NULL) deinitWifi();
  if (BLEDevice::getInitialized()) deinitBle();
}

void RadioManager::deinitWifi() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  delay(50);
  LOG_DBG("RADIO", "WiFi deinitialized");
}

void RadioManager::deinitBle() {
  BLEDevice::deinit(false);
  delay(50);
  LOG_DBG("RADIO", "BLE deinitialized");
}

bool RadioManager::isDisclaimerAcknowledged() const {
  Preferences prefs;
  prefs.begin("biscuit", true);
  bool ack = prefs.getBool("disc_ack", false);
  prefs.end();
  return ack;
}

void RadioManager::setDisclaimerAcknowledged() {
  Preferences prefs;
  prefs.begin("biscuit", false);
  prefs.putBool("disc_ack", true);
  prefs.end();
}
