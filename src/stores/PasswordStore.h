#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct PasswordEntry {
  std::string site;
  std::string username;
  std::string password;
};

// Password manager store: one file, AES-256-GCM under a key derived from the master password
// (PBKDF2-HMAC-SHA256, random salt). Entries and key exist in RAM only while unlocked.
// It lives under /biscuit so duress mode and Quick Wipe cover it.
class PasswordStore {
 private:
  static PasswordStore instance;
  std::vector<PasswordEntry> entries;
  uint8_t key[32] = {};
  uint8_t salt[16] = {};
  uint32_t iterations = 0;
  bool unlocked = false;

  static constexpr size_t MAX_ENTRIES = 50;

  PasswordStore() = default;
  bool saveToFile() const;

 public:
  PasswordStore(const PasswordStore&) = delete;
  PasswordStore& operator=(const PasswordStore&) = delete;

  static PasswordStore& getInstance() { return instance; }

  // An encrypted store exists (unlock it), or not (create one; that also imports the
  // entries of the old XOR-obfuscated /.crosspoint/passwords.json and deletes it).
  bool hasStore() const;
  bool hasLegacyStore() const;
  bool unlock(const std::string& masterPassword);  // false: wrong password or unreadable file
  bool create(const std::string& masterPassword);
  void lock();
  bool isUnlocked() const { return unlocked; }

  bool addEntry(const std::string& site, const std::string& username, const std::string& password);
  bool removeEntry(size_t index);

  const std::vector<PasswordEntry>& getEntries() const { return entries; }
  size_t size() const { return entries.size(); }
};

#define PASSWORD_STORE PasswordStore::getInstance()
