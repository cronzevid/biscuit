#pragma once
#include <cstdint>

/**
 * Manages WiFi/BLE radio coexistence on ESP32-C3.
 * The radio is shared — WiFi and BLE cannot run simultaneously.
 * Call ensureWifi() before any WiFi operation and ensureBle() before any BLE operation.
 */
class RadioManager {
 public:
  enum class RadioState { OFF, WIFI, BLE };

  static RadioManager& getInstance() {
    static RadioManager instance;
    return instance;
  }

  // Ensure WiFi is available (deinits BLE if active)
  bool ensureWifi();

  // Ensure BLE is available (deinits WiFi if active)
  bool ensureBle();

  // Shut down all radios
  void shutdown();

  RadioState getState() const;

  // Identity applied whenever ensureWifi() starts Wi-Fi (Ghost: rotating or cloned MAC, TX power).
  // nullptr restores the factory MAC. Session only.
  void setMacOverride(const uint8_t* mac);
  bool macOverride(uint8_t out[6]) const;
  void setTxPower(int8_t quarterDbm) { txPower = quarterDbm; }

  // RF silence (Automation action): ensureWifi()/ensureBle() refuse until the next restart.
  void setSilenced(bool on) { silenced = on; }
  bool isSilenced() const { return silenced; }

  // Check if disclaimer has been acknowledged (stored in NVS)
  bool isDisclaimerAcknowledged() const;
  void setDisclaimerAcknowledged();

 private:
  RadioManager() = default;
  bool silenced = false;
  bool hasMacOverride = false;
  uint8_t overrideMac[6] = {};
  int8_t txPower = 0;  // 0 = driver default
  void applyIdentity();

  void deinitWifi();
  void deinitBle();
};

#define RADIO RadioManager::getInstance()
