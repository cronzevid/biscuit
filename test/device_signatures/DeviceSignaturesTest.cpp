#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "util/DeviceSignatures.h"

namespace {

std::vector<uint8_t> ad(uint8_t type, std::initializer_list<uint8_t> data) {
  std::vector<uint8_t> out{static_cast<uint8_t>(data.size() + 1), type};
  out.insert(out.end(), data);
  return out;
}

TEST(DeviceSignatures, FlipperServiceUuid) {
  const auto flipper = ad(0x03, {0x81, 0x30});  // 16-bit UUID 0x3081 (black Flipper)
  EXPECT_TRUE(signatures::isFlipper(flipper.data(), flipper.size()));
  const auto other = ad(0x03, {0x0F, 0x18});
  EXPECT_FALSE(signatures::isFlipper(other.data(), other.size()));
}

TEST(DeviceSignatures, MetaGlassesUnlessPhoneIdsToo) {
  const auto glasses = ad(0xFF, {0xAB, 0x01, 0x02});  // company 0x01AB
  EXPECT_TRUE(signatures::isMetaGlasses(glasses.data(), glasses.size()));
  auto phone = glasses;
  const auto apple = ad(0xFF, {0x4C, 0x00, 0x10});
  phone.insert(phone.end(), apple.begin(), apple.end());
  EXPECT_FALSE(signatures::isMetaGlasses(phone.data(), phone.size()));
}

TEST(DeviceSignatures, FlockByNameOrMakerData) {
  EXPECT_TRUE(signatures::isFlock(nullptr, 0, "Penguin-1234"));
  const auto xuntong = ad(0xFF, {0xC8, 0x09, 0x00});
  EXPECT_TRUE(signatures::isFlock(xuntong.data(), xuntong.size(), ""));
  const auto deviceInfoOnly = ad(0x03, {0x0A, 0x18});  // 0x180A alone is common
  EXPECT_FALSE(signatures::isFlock(deviceInfoOnly.data(), deviceInfoOnly.size(), "Speaker"));
}

TEST(DeviceSignatures, PwnagotchiAndPineapple) {
  const uint8_t pwn[6] = {0xDE, 0xAD, 0xBE, 0xEF, 0xDE, 0xAD};
  EXPECT_TRUE(signatures::isPwnagotchi(pwn));
  const uint8_t hak5[6] = {0x02, 0xC0, 0xCA, 0x11, 0x22, 0x33};
  EXPECT_STREQ(signatures::pineappleVendor(hak5, /*open=*/false), "Hak5");
  EXPECT_EQ(signatures::pineappleVendor(hak5, /*open=*/true), nullptr);
  const uint8_t alfa[6] = {0x00, 0xC0, 0xCA, 0x01, 0x02, 0x03};
  EXPECT_STREQ(signatures::pineappleVendor(alfa, /*open=*/true), "Alfa");
  EXPECT_EQ(signatures::pineappleVendor(alfa, /*open=*/false), nullptr);
}

}  // namespace
