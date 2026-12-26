#include "PasswordStore.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <Logging.h>
#include <ObfuscationUtils.h>
#include <mbedtls/gcm.h>
#include <mbedtls/pkcs5.h>

#include <cstring>
#include <memory>
#include <new>

#include "util/TrueRandom.h"

PasswordStore PasswordStore::instance;

namespace {
constexpr char STORE_FILE[] = "/biscuit/passwords.bin";
constexpr char LEGACY_FILE[] = "/.crosspoint/passwords.json";

// File: "BPW1" | iterations (u32 LE) | salt[16] | iv[12] | tag[16] | AES-256-GCM(JSON)
constexpr uint8_t MAGIC[4] = {'B', 'P', 'W', '1'};
constexpr size_t SALT_LEN = 16;
constexpr size_t IV_LEN = 12;
constexpr size_t TAG_LEN = 16;
constexpr size_t HEADER_LEN = sizeof(MAGIC) + 4 + SALT_LEN + IV_LEN + TAG_LEN;
constexpr size_t MAX_FILE_LEN = 64 * 1024;
// ~1 s on the C3 with the SHA accelerator; stored per file so it can be raised later.
constexpr uint32_t DEFAULT_ITERATIONS = 10000;
constexpr uint32_t MAX_ITERATIONS = 1000000;

bool deriveKey(const std::string& password, const uint8_t* salt, const uint32_t iterations, uint8_t key[32]) {
  return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, reinterpret_cast<const unsigned char*>(password.data()),
                                       password.size(), salt, SALT_LEN, iterations, 32, key) == 0;
}

void wipe(void* p, const size_t n) {
  volatile auto* b = static_cast<volatile uint8_t*>(p);
  for (size_t i = 0; i < n; i++) b[i] = 0;
}

void wipe(String& s) {
  if (s.length()) wipe(s.begin(), s.length());
}

}  // namespace

bool PasswordStore::hasStore() const { return Storage.exists(STORE_FILE); }

bool PasswordStore::hasLegacyStore() const { return Storage.exists(LEGACY_FILE); }

void PasswordStore::lock() {
  for (auto& e : entries) {
    wipe(e.username.data(), e.username.size());
    wipe(e.password.data(), e.password.size());
  }
  entries.clear();
  wipe(key, sizeof(key));
  unlocked = false;
}

bool PasswordStore::unlock(const std::string& masterPassword) {
  lock();
  Storage.recoverAtomic(STORE_FILE);
  HalFile file = Storage.open(STORE_FILE);
  if (!file) return false;
  const size_t len = file.size();
  if (len < HEADER_LEN || len > MAX_FILE_LEN) {
    file.close();
    LOG_ERR("PWS", "Bad store size %u", static_cast<unsigned>(len));
    return false;
  }
  std::unique_ptr<uint8_t[]> raw(new (std::nothrow) uint8_t[len]);
  const size_t cipherLen = len - HEADER_LEN;
  std::unique_ptr<uint8_t[]> plain(new (std::nothrow) uint8_t[cipherLen + 1]);
  if (!raw || !plain) {
    file.close();
    return false;
  }
  const bool readOk = file.read(raw.get(), len) == static_cast<int>(len);
  file.close();
  if (!readOk || memcmp(raw.get(), MAGIC, sizeof(MAGIC)) != 0) return false;

  const uint8_t* p = raw.get() + sizeof(MAGIC);
  uint32_t iters = p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
  p += 4;
  if (iters == 0 || iters > MAX_ITERATIONS) return false;
  const uint8_t* fileSalt = p;
  const uint8_t* iv = fileSalt + SALT_LEN;
  const uint8_t* tag = iv + IV_LEN;
  const uint8_t* cipher = tag + TAG_LEN;

  uint8_t derived[32];
  if (!deriveKey(masterPassword, fileSalt, iters, derived)) return false;

  mbedtls_gcm_context gcm;
  mbedtls_gcm_init(&gcm);
  bool ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, derived, 256) == 0 &&
            mbedtls_gcm_auth_decrypt(&gcm, cipherLen, iv, IV_LEN, nullptr, 0, tag, TAG_LEN, cipher, plain.get()) == 0;
  mbedtls_gcm_free(&gcm);
  if (!ok) {  // wrong password (tag mismatch) or a damaged file
    wipe(derived, sizeof(derived));
    return false;
  }
  plain[cipherLen] = 0;

  JsonDocument doc;
  ok = !deserializeJson(doc, reinterpret_cast<const char*>(plain.get()), cipherLen);
  wipe(plain.get(), cipherLen);
  if (!ok) {
    wipe(derived, sizeof(derived));
    return false;
  }
  for (JsonObject obj : doc["entries"].as<JsonArray>()) {
    if (entries.size() >= MAX_ENTRIES) break;
    entries.push_back({obj["site"] | std::string(""), obj["username"] | std::string(""),
                       obj["password"] | std::string("")});
  }
  doc.clear();

  memcpy(key, derived, sizeof(key));
  wipe(derived, sizeof(derived));
  memcpy(salt, fileSalt, SALT_LEN);
  iterations = iters;
  unlocked = true;
  LOG_DBG("PWS", "Unlocked %zu entries", entries.size());
  return true;
}

bool PasswordStore::create(const std::string& masterPassword) {
  lock();
  trueRandomFill(salt, sizeof(salt));
  iterations = DEFAULT_ITERATIONS;
  if (!deriveKey(masterPassword, salt, iterations, key)) return false;

  // Import the old XOR-obfuscated store once.
  const bool legacy = hasLegacyStore();
  if (legacy) {
    String json = Storage.readFile(LEGACY_FILE);
    JsonDocument doc;
    if (!json.isEmpty() && !deserializeJson(doc, json)) {
      for (JsonObject obj : doc["entries"].as<JsonArray>()) {
        if (entries.size() >= MAX_ENTRIES) break;
        PasswordEntry e;
        e.site = obj["site"] | std::string("");
        bool decoded = false;
        e.username = obfuscation::deobfuscateFromBase64(obj["username_obf"] | "", &decoded);
        if (!decoded) e.username = obj["username"] | std::string("");
        decoded = false;
        e.password = obfuscation::deobfuscateFromBase64(obj["password_obf"] | "", &decoded);
        if (!decoded) e.password = obj["password"] | std::string("");
        entries.push_back(std::move(e));
      }
    }
    wipe(json);
  }

  unlocked = true;
  if (!saveToFile()) {
    lock();
    return false;
  }
  if (legacy) Storage.remove(LEGACY_FILE);  // only once the encrypted copy is on the card
  return true;
}

bool PasswordStore::saveToFile() const {
  if (!unlocked) return false;

  JsonDocument doc;
  JsonArray arr = doc["entries"].to<JsonArray>();
  for (const auto& entry : entries) {
    JsonObject obj = arr.add<JsonObject>();
    obj["site"] = entry.site;
    obj["username"] = entry.username;
    obj["password"] = entry.password;
  }
  String json;
  serializeJson(doc, json);
  doc.clear();
  const size_t plainLen = json.length();
  if (plainLen == 0 || HEADER_LEN + plainLen > MAX_FILE_LEN) {
    wipe(json);
    return false;
  }

  std::unique_ptr<uint8_t[]> out(new (std::nothrow) uint8_t[HEADER_LEN + plainLen]);
  if (!out) {
    wipe(json);
    return false;
  }
  uint8_t* p = out.get();
  memcpy(p, MAGIC, sizeof(MAGIC));
  p += sizeof(MAGIC);
  for (int i = 0; i < 4; i++) *p++ = static_cast<uint8_t>(iterations >> (8 * i));
  memcpy(p, salt, SALT_LEN);
  uint8_t* iv = p + SALT_LEN;
  uint8_t* tag = iv + IV_LEN;
  uint8_t* cipher = tag + TAG_LEN;
  trueRandomFill(iv, IV_LEN);  // fresh nonce per save; never reused with the same key

  mbedtls_gcm_context gcm;
  mbedtls_gcm_init(&gcm);
  const bool ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
                  mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, plainLen, iv, IV_LEN, nullptr, 0,
                                            reinterpret_cast<const uint8_t*>(json.c_str()), cipher, TAG_LEN,
                                            tag) == 0;
  mbedtls_gcm_free(&gcm);
  wipe(json);
  if (!ok) return false;

  Storage.mkdir("/biscuit");
  return Storage.writeFileAtomic(STORE_FILE, out.get(), HEADER_LEN + plainLen);
}

bool PasswordStore::addEntry(const std::string& site, const std::string& username, const std::string& password) {
  if (!unlocked || entries.size() >= MAX_ENTRIES) return false;
  entries.push_back({site, username, password});
  if (saveToFile()) return true;
  entries.pop_back();  // keep RAM and card in step
  return false;
}

bool PasswordStore::removeEntry(size_t index) {
  if (!unlocked || index >= entries.size()) return false;
  const PasswordEntry removed = entries[index];
  entries.erase(entries.begin() + index);
  if (saveToFile()) return true;
  entries.insert(entries.begin() + index, removed);
  return false;
}
