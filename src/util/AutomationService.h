#pragma once
#include <cstdint>

// Runs the rules edited in the Automation app (/biscuit/automation.dat) while the device is on.
// Deep sleep on the Xteink C3 boards cuts battery power, so nothing runs while it sleeps.
namespace automation {

struct Rule {
  enum TriggerType : uint8_t { WIFI_APPEAR, WIFI_DISAPPEAR, TIMER, NONE };
  enum ActionType : uint8_t { LOG_EVENT, ENABLE_RF_SILENCE, SHOW_ALERT, NONE_ACT };
  TriggerType trigger = NONE;
  ActionType action = NONE_ACT;
  char triggerValue[33] = {};  // SSID or "HH:MM" time
  bool enabled = true;
};

constexpr int MAX_RULES = 10;
constexpr const char* RULES_PATH = "/biscuit/automation.dat";

// Parses "H:MM"/"HH:MM" (24 h). Returns false for anything else.
bool parseTime(const char* text, int& hour, int& minute);

// Re-read the rules file (after the app saved it, or after the /biscuit tree was swapped).
void reload();

// Called every main-loop pass; does real work at most once a second.
void tick();

}  // namespace automation
