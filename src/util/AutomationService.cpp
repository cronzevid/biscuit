#include "AutomationService.h"

#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalStorage.h>
#include <Logging.h>
#include <WiFi.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#include "MappedInputManager.h"
#include "activities/Activity.h"
#include "activities/ActivityManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/RadioManager.h"

namespace automation {

namespace {

// Background Wi-Fi scans cost battery and heap churn, so they are spaced out and only run
// when an enabled Wi-Fi rule exists and no app is using the radio.
constexpr unsigned long WIFI_SCAN_INTERVAL_MS = 3UL * 60UL * 1000UL;
constexpr unsigned long TICK_MS = 1000;
constexpr const char* EVENT_LOG = "/biscuit/logs/eventlog.csv";  // the Event Logger app's file

Rule rules[MAX_RULES];
int ruleCount = 0;
bool loaded = false;

// Per rule: Wi-Fi presence seen by the last scan (-1 = no baseline yet), and the day a timer last fired.
int8_t wifiSeen[MAX_RULES];
int16_t timerFiredDay[MAX_RULES];

unsigned long lastTick = 0;
unsigned long lastScanStart = 0;
bool scanRunning = false;
uint32_t scanVisit = 0;  // screen visit when the scan started
std::string pendingAlert;

class AlertActivity final : public Activity {
  std::string text;

 public:
  AlertActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string text)
      : Activity("AutomationAlert", renderer, mappedInput), text(std::move(text)) {}

  void onEnter() override {
    Activity::onEnter();
    requestUpdate();
  }

  void loop() override {
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) ||
        mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      finish();
    }
  }

  void render(RenderLock&&) override {
    const auto& metrics = UITheme::getInstance().getMetrics();
    renderer.clearScreen();
    GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                   "Automation");
    const int y = renderer.getScreenHeight() / 2 - renderer.getLineHeight(UI_12_FONT_ID);
    renderer.drawCenteredText(UI_12_FONT_ID, y, "Alert", true, EpdFontFamily::BOLD);
    renderer.drawCenteredText(UI_10_FONT_ID, y + renderer.getLineHeight(UI_12_FONT_ID) + 12, text.c_str());
    const auto labels = mappedInput.mapLabels("", "OK", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    renderer.displayBuffer();
  }
};

void describe(const Rule& r, char* out, size_t size) {
  switch (r.trigger) {
    case Rule::WIFI_APPEAR:
      snprintf(out, size, "WiFi appeared: %s", r.triggerValue);
      break;
    case Rule::WIFI_DISAPPEAR:
      snprintf(out, size, "WiFi gone: %s", r.triggerValue);
      break;
    case Rule::TIMER:
      snprintf(out, size, "Timer %s", r.triggerValue);
      break;
    default:
      snprintf(out, size, "Rule");
      break;
  }
}

void fire(const Rule& r) {
  char what[64];
  describe(r, what, sizeof(what));
  LOG_INF("AUTO", "Fired: %s (action %d)", what, static_cast<int>(r.action));

  switch (r.action) {
    case Rule::LOG_EVENT: {
      Storage.mkdir("/biscuit/logs");
      auto file = Storage.open(EVENT_LOG, O_WRITE | O_CREAT | O_APPEND);
      if (file) {
        char line[128];
        snprintf(line, sizeof(line), "%llu,Automation: %s\n", static_cast<unsigned long long>(millis()), what);
        file.print(line);
        file.close();
      }
      break;
    }
    case Rule::ENABLE_RF_SILENCE:
      RADIO.setSilenced(true);
      RADIO.shutdown();
      pendingAlert = std::string(what) + " - RF silence until restart";
      break;
    case Rule::SHOW_ALERT:
      pendingAlert = what;
      break;
    default:
      break;
  }
}

bool hasWifiRules() {
  for (int i = 0; i < ruleCount; i++) {
    const auto t = rules[i].trigger;
    if (rules[i].enabled && (t == Rule::WIFI_APPEAR || t == Rule::WIFI_DISAPPEAR) && rules[i].triggerValue[0]) {
      return true;
    }
  }
  return false;
}

void checkTimers() {
  struct tm now {};
  if (!halClock.localTime(now)) return;  // no trusted wall clock yet
  for (int i = 0; i < ruleCount; i++) {
    const Rule& r = rules[i];
    int hour = 0;
    int minute = 0;
    if (!r.enabled || r.trigger != Rule::TIMER || !parseTime(r.triggerValue, hour, minute)) continue;
    if (now.tm_hour == hour && now.tm_min == minute && timerFiredDay[i] != now.tm_yday) {
      timerFiredDay[i] = static_cast<int16_t>(now.tm_yday);
      fire(r);
    }
  }
}

void finishScan(const int found) {
  for (int i = 0; i < ruleCount; i++) {
    const Rule& r = rules[i];
    if (!r.enabled || (r.trigger != Rule::WIFI_APPEAR && r.trigger != Rule::WIFI_DISAPPEAR)) continue;
    bool present = false;
    for (int n = 0; n < found && !present; n++) present = WiFi.SSID(n) == r.triggerValue;
    const int8_t before = wifiSeen[i];
    wifiSeen[i] = present ? 1 : 0;
    if (before < 0) continue;  // first scan only sets the baseline
    if ((r.trigger == Rule::WIFI_APPEAR && !before && present) ||
        (r.trigger == Rule::WIFI_DISAPPEAR && before && !present)) {
      fire(r);
    }
  }
}

void stepWifi(const unsigned long now) {
  if (scanRunning) {
    const int16_t result = WiFi.scanComplete();
    if (result == WIFI_SCAN_RUNNING) return;
    scanRunning = false;
    // A screen opened meanwhile may be using Wi-Fi (and its own scan results): leave both alone.
    if (activityManager.visit() != scanVisit) return;
    if (result >= 0) finishScan(result);
    WiFi.scanDelete();
    if (WiFi.getMode() == WIFI_MODE_STA && WiFi.status() != WL_CONNECTED) RADIO.shutdown();
    return;
  }
  if (now - lastScanStart < WIFI_SCAN_INTERVAL_MS && lastScanStart != 0) return;
  if (!hasWifiRules() || RADIO.isSilenced() || RADIO.getState() != RadioManager::RadioState::OFF) return;
  if (!RADIO.ensureWifi()) return;
  lastScanStart = now;
  scanVisit = activityManager.visit();
  scanRunning = WiFi.scanNetworks(/*async=*/true, /*show_hidden=*/false) == WIFI_SCAN_RUNNING;
  if (!scanRunning) RADIO.shutdown();
}

}  // namespace

bool parseTime(const char* text, int& hour, int& minute) {
  int h = -1;
  int m = -1;
  char tail = 0;
  if (!text || sscanf(text, "%d:%d%c", &h, &m, &tail) != 2) return false;
  if (h < 0 || h > 23 || m < 0 || m > 59) return false;
  hour = h;
  minute = m;
  return true;
}

void reload() {
  ruleCount = 0;
  loaded = true;
  for (int i = 0; i < MAX_RULES; i++) {
    wifiSeen[i] = -1;
    timerFiredDay[i] = -1;
  }
  auto file = Storage.open(RULES_PATH);
  if (!file) return;
  uint8_t count = 0;
  file.read(&count, 1);
  for (int i = 0; i < count && i < MAX_RULES; i++) {
    Rule r = {};
    if (file.read(reinterpret_cast<uint8_t*>(&r), sizeof(Rule)) != sizeof(Rule)) break;
    r.triggerValue[sizeof(r.triggerValue) - 1] = '\0';  // file contents are untrusted
    rules[ruleCount++] = r;
  }
  file.close();
}

void tick() {
  const unsigned long now = millis();
  if (now - lastTick < TICK_MS) return;
  lastTick = now;
  if (activityManager.requiresExclusiveStorageLoop()) return;  // SD card handed to a USB host
  if (!loaded) reload();

  if (!pendingAlert.empty() && !activityManager.isLocked() && !activityManager.hasPendingAction()) {
    activityManager.pushActivity(std::make_unique<AlertActivity>(activityManager.getRenderer(),
                                                                 activityManager.getMappedInput(), pendingAlert));
    pendingAlert.clear();
  }
  if (ruleCount == 0) return;

  checkTimers();
  stepWifi(now);
}

}  // namespace automation
