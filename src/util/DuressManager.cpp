#include "DuressManager.h"

#include <HalStorage.h>
#include <Logging.h>

#include "AutomationService.h"

namespace duress {

namespace {
// Pre-encryption password store (XOR-obfuscated) lives outside /biscuit until the manager migrates it.
constexpr const char* LEGACY_PASSWORDS = "/.crosspoint/passwords.json";
constexpr const char* VAULT_LEGACY_PASSWORDS = "/.biscuit_vault/passwords.json";
constexpr const char* VAULT_SECURITY = "/.biscuit_vault/security.dat";
constexpr const char* SECURITY = "/biscuit/security.dat";
}  // namespace

bool active() { return Storage.exists(VAULT_DIR); }

const char* lockConfigPath() { return active() ? VAULT_SECURITY : SECURITY; }

void enter() {
  if (active()) return;
  if (Storage.exists(DATA_DIR)) {
    if (!Storage.rename(DATA_DIR, VAULT_DIR)) {
      LOG_ERR("DURESS", "Cannot move %s to the vault", DATA_DIR);
      return;
    }
  } else {
    Storage.mkdir(VAULT_DIR);
  }
  if (Storage.exists(LEGACY_PASSWORDS)) Storage.rename(LEGACY_PASSWORDS, VAULT_LEGACY_PASSWORDS);
  if (!Storage.exists(DECOY_DIR) || !Storage.rename(DECOY_DIR, DATA_DIR)) Storage.mkdir(DATA_DIR);
  automation::reload();  // the decoy tree has its own (usually no) rules
  LOG_INF("DURESS", "Duress mode on");
}

void leave() {
  if (!active()) return;
  // Keep what was written during duress as the next decoy.
  if (Storage.exists(DATA_DIR)) {
    if (Storage.exists(DECOY_DIR)) Storage.removeDir(DECOY_DIR);
    if (!Storage.rename(DATA_DIR, DECOY_DIR)) Storage.removeDir(DATA_DIR);
  }
  if (Storage.exists(VAULT_LEGACY_PASSWORDS)) {
    Storage.remove(LEGACY_PASSWORDS);
    Storage.rename(VAULT_LEGACY_PASSWORDS, LEGACY_PASSWORDS);
  }
  if (!Storage.rename(VAULT_DIR, DATA_DIR)) {
    LOG_ERR("DURESS", "Cannot restore %s from the vault", DATA_DIR);
    return;
  }
  automation::reload();
  LOG_INF("DURESS", "Duress mode off");
}

}  // namespace duress
