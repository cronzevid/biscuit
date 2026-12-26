#include "TotpActivity.h"

#include <GfxRenderer.h>
#include <HalStorage.h>
#include <mbedtls/md.h>
#include <time.h>

#include <cstring>
#include <vector>

#include "MappedInputManager.h"
#include "activities/util/ConfirmationActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/TotpCore.h"

// ---- Base32 decode ----
int TotpActivity::base32Decode(const char* input, uint8_t* output, int outLen) {
  return TotpCore::base32Decode(input, output, outLen);
}

uint32_t TotpActivity::generateTotp(const uint8_t* key, int keyLen, uint64_t counter, int digits) {
  uint8_t msg[8];
  TotpCore::counterBytes(counter, msg);
  uint8_t hmac[20];
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA1), 1);
  mbedtls_md_hmac_starts(&ctx, key, keyLen);
  mbedtls_md_hmac_update(&ctx, msg, 8);
  mbedtls_md_hmac_finish(&ctx, hmac);
  mbedtls_md_free(&ctx);
  return TotpCore::truncate(hmac, digits);
}

uint32_t TotpActivity::currentCode() const {
  if (selectedIndex < 0 || selectedIndex >= accountCount) return 0;
  const Account& acc = accounts[selectedIndex];
  uint8_t key[40];
  int keyLen = base32Decode(acc.secret, key, sizeof(key));
  if (keyLen <= 0) return 0;
  uint64_t t = (uint64_t)time(nullptr) / acc.period;
  uint32_t code = generateTotp(key, keyLen, t, acc.digits);
  volatile uint8_t* vkey = key;
  for (size_t i = 0; i < sizeof(key); i++) vkey[i] = 0;
  return code;
}

// ---- Storage ----
void TotpActivity::loadAccounts() {
  accountCount = 0;
  Storage.recoverAtomic(SAVE_PATH);
  auto file = Storage.open(SAVE_PATH);
  if (!file) return;
  file.read(reinterpret_cast<uint8_t*>(&accountCount), sizeof(accountCount));
  if (accountCount < 0 || accountCount > MAX_ACCOUNTS) { accountCount = 0; file.close(); return; }
  const int expected = static_cast<int>(sizeof(Account) * accountCount);
  if (file.read(reinterpret_cast<uint8_t*>(accounts), expected) != expected) accountCount = 0;
  file.close();
  for (int i = 0; i < accountCount; i++) {
    accounts[i].name[sizeof(accounts[i].name) - 1] = '\0';
    accounts[i].secret[sizeof(accounts[i].secret) - 1] = '\0';
    TotpCore::sanitizeParams(accounts[i].digits, accounts[i].period);
  }
}

void TotpActivity::saveAccounts() {
  Storage.mkdir("/biscuit");
  // One buffer + atomic swap: a power loss mid-save must not wipe every account.
  std::vector<uint8_t> buf(sizeof(accountCount) + sizeof(Account) * accountCount);
  memcpy(buf.data(), &accountCount, sizeof(accountCount));
  memcpy(buf.data() + sizeof(accountCount), accounts, sizeof(Account) * accountCount);
  Storage.writeFileAtomic(SAVE_PATH, buf.data(), buf.size());
  volatile uint8_t* wipe = buf.data();
  for (size_t i = 0; i < buf.size(); i++) wipe[i] = 0;
}

// ---- Lifecycle ----
void TotpActivity::onEnter() {
  Activity::onEnter();
  loadAccounts();
  state = ACCOUNT_LIST;
  selectedIndex = 0;
  requestUpdate();
}

void TotpActivity::onExit() { Activity::onExit(); }

// ---- Loop ----
void TotpActivity::loop() {
  if (state == ACCOUNT_LIST) {
    if (mappedInput.wasPressed(MappedInputManager::Button::Back)) { finish(); return; }
    if (mappedInput.wasPressed(MappedInputManager::Button::Up)) {
      int total = accountCount + 1;
      selectedIndex = ButtonNavigator::previousIndex(selectedIndex, total);
      requestUpdate();
    }
    if (mappedInput.wasPressed(MappedInputManager::Button::Down)) {
      int total = accountCount + 1;
      selectedIndex = ButtonNavigator::nextIndex(selectedIndex, total);
      requestUpdate();
    }
    if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
      if (selectedIndex == accountCount) {
        // "Add Account"
        state = ADD_ACCOUNT;
        memset(pendingName, 0, sizeof(pendingName));
        startActivityForResult(
            std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, "Account Name", "", 31),
            [this](const ActivityResult& r) {
              if (r.isCancelled) { state = ACCOUNT_LIST; return; }
              const auto& text = std::get<KeyboardResult>(r.data).text;
              strncpy(pendingName, text.c_str(), sizeof(pendingName) - 1);
              startActivityForResult(
                  std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, "Base32 Secret", "", 64),
                  [this](const ActivityResult& r2) {
                    state = ACCOUNT_LIST;
                    if (r2.isCancelled) return;
                    const auto& sec = std::get<KeyboardResult>(r2.data).text;
                    const char* problem = accountCount >= MAX_ACCOUNTS     ? "Account list full (16)"
                                          : !TotpCore::isValidSecret(sec.c_str()) ? "Invalid secret"
                                          : pendingName[0] == '\0'               ? "Name required"
                                                                                 : nullptr;
                    if (problem) {
                      snprintf(msgBuf, sizeof(msgBuf), "%s", problem);
                      msgUntilMs = millis() + 1500;
                      requestUpdate();
                      return;
                    }
                    Account& acc = accounts[accountCount++];
                    memset(&acc, 0, sizeof(acc));
                    strncpy(acc.name, pendingName, sizeof(acc.name) - 1);
                    strncpy(acc.secret, sec.c_str(), sizeof(acc.secret) - 1);
                    acc.digits = 6;
                    acc.period = 30;
                    saveAccounts();
                  });
            });
      } else {
        state = SHOW_CODE;
        requestUpdate();
      }
    }
    // Left on an account: delete it (after confirmation).
    if (mappedInput.wasReleased(MappedInputManager::Button::Left) && selectedIndex < accountCount) {
      const int index = selectedIndex;
      startActivityForResult(
          std::make_unique<ConfirmationActivity>(renderer, mappedInput, "Delete account?", accounts[index].name),
          [this, index](const ActivityResult& r) {
            if (r.isCancelled || index >= accountCount) return;
            for (int i = index; i < accountCount - 1; i++) accounts[i] = accounts[i + 1];
            accountCount--;
            memset(&accounts[accountCount], 0, sizeof(Account));  // drop the secret from RAM
            if (selectedIndex > accountCount) selectedIndex = accountCount;
            saveAccounts();
            requestUpdate();
          });
    }
    if (msgUntilMs && millis() >= msgUntilMs) {
      msgUntilMs = 0;
      requestUpdate();
    }
    return;
  }

  if (state == SHOW_CODE) {
    if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
      state = ACCOUNT_LIST;
      requestUpdate();
      return;
    }
    // Auto-refresh once per second
    static unsigned long lastMs = 0;
    if (millis() - lastMs >= 1000) { lastMs = millis(); requestUpdate(); }
    return;
  }
}

// ---- Render ----
void TotpActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, "Authenticator");

  if (state == ACCOUNT_LIST) renderList();
  else if (state == SHOW_CODE) renderCode();

  renderer.displayBuffer();
}

void TotpActivity::renderList() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int listTop = metrics.topPadding + metrics.headerHeight;
  const int listH = pageHeight - listTop - metrics.buttonHintsHeight;
  const int total = accountCount + 1;

  GUI.drawList(renderer, Rect{0, listTop, pageWidth, listH}, total, selectedIndex,
    [this](int i) -> std::string {
      if (i < accountCount) return accounts[i].name;
      return "+ Add Account";
    });

  if (msgUntilMs && millis() < msgUntilMs) GUI.drawPopup(renderer, msgBuf);

  const auto labels = mappedInput.mapLabels("Back", "Select", selectedIndex < accountCount ? "Delete" : "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  GUI.drawSideButtonHints(renderer, "^", "v");
}

void TotpActivity::renderCode() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int top = metrics.topPadding + metrics.headerHeight + 20;

  if (selectedIndex < 0 || selectedIndex >= accountCount) return;

  renderer.drawCenteredText(UI_10_FONT_ID, top, accounts[selectedIndex].name);

  if (!TotpCore::clockLooksValid(time(nullptr))) {
    // Same guard as QR TOTP: without a synced clock every code would be wrong.
    renderer.drawCenteredText(UI_12_FONT_ID, top + 50, "Clock not set", true, EpdFontFamily::BOLD);
    renderer.drawCenteredText(UI_10_FONT_ID, top + 80, "Connect to WiFi to sync time.");
    const auto hints = mappedInput.mapLabels("Back", "", "", "");
    GUI.drawButtonHints(renderer, hints.btn1, hints.btn2, hints.btn3, hints.btn4);
    return;
  }

  uint32_t code = currentCode();
  char codeBuf[16];
  snprintf(codeBuf, sizeof(codeBuf), "%0*lu", static_cast<int>(accounts[selectedIndex].digits),
           (unsigned long)code);
  renderer.drawCenteredText(UI_12_FONT_ID, top + 50, codeBuf, true, EpdFontFamily::BOLD);

  // Progress bar (30-second countdown)
  time_t now = time(nullptr);
  int period = accounts[selectedIndex].period;
  int elapsed = (int)(now % period);
  int remaining = period - elapsed;
  const int barW = pageWidth - 80;
  const int barH = 12;
  const int barX = 40;
  const int barY = top + 110;
  renderer.drawRect(barX, barY, barW, barH, true);
  int fill = (barW * remaining) / period;
  if (fill > 0) renderer.fillRect(barX, barY, fill, barH, true);

  char timeBuf[16];
  snprintf(timeBuf, sizeof(timeBuf), "%ds", remaining);
  renderer.drawCenteredText(SMALL_FONT_ID, barY + barH + 6, timeBuf);

  const auto labels = mappedInput.mapLabels("Back", "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}
