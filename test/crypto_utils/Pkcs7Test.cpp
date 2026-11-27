#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "util/Pkcs7.h"

namespace {

TEST(Pkcs7, PaddedSizeAlwaysAddsPadding) {
  EXPECT_EQ(Pkcs7::paddedSize(0), 16u);
  EXPECT_EQ(Pkcs7::paddedSize(1), 16u);
  EXPECT_EQ(Pkcs7::paddedSize(15), 16u);
  // Regression: block-aligned input used to get no padding at all, so decrypting stripped
  // (or rejected) the file's real last bytes.
  EXPECT_EQ(Pkcs7::paddedSize(16), 32u);
  EXPECT_EQ(Pkcs7::paddedSize(17), 32u);
  EXPECT_EQ(Pkcs7::paddedSize(32 * 1024), 32u * 1024 + 16);
}

TEST(Pkcs7, RoundTripAllSmallSizes) {
  for (uint32_t len = 0; len <= 64; len++) {
    std::vector<uint8_t> buf(Pkcs7::paddedSize(len));
    // Worst case for the old code: content that itself ends in a plausible pad byte.
    for (uint32_t i = 0; i < len; i++) buf[i] = static_cast<uint8_t>((i % 3 == 0) ? 0x01 : 0x10);
    Pkcs7::pad(buf.data(), len);
    EXPECT_EQ(Pkcs7::unpaddedSize(buf.data(), static_cast<uint32_t>(buf.size())), static_cast<int32_t>(len))
        << "len=" << len;
  }
}

TEST(Pkcs7, RejectsMalformedPadding) {
  std::vector<uint8_t> buf(16, 0x00);
  EXPECT_EQ(Pkcs7::unpaddedSize(buf.data(), 16), -1);  // pad byte 0

  buf[15] = 17;
  EXPECT_EQ(Pkcs7::unpaddedSize(buf.data(), 16), -1);  // pad byte > block

  buf.assign(16, 0x04);
  buf[13] = 0x03;
  EXPECT_EQ(Pkcs7::unpaddedSize(buf.data(), 16), -1);  // inconsistent pad bytes

  EXPECT_EQ(Pkcs7::unpaddedSize(buf.data(), 0), -1);
  EXPECT_EQ(Pkcs7::unpaddedSize(buf.data(), 15), -1);  // not block aligned
}

TEST(Pkcs7, FullPaddingBlock) {
  std::vector<uint8_t> buf(16, 0x10);
  EXPECT_EQ(Pkcs7::unpaddedSize(buf.data(), 16), 0);
}

}  // namespace
