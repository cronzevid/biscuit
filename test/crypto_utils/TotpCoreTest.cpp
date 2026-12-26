#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "util/TotpCore.h"

namespace {

std::string decode(const char* input, int outLen = 64) {
  uint8_t out[64] = {};
  const int n = TotpCore::base32Decode(input, out, outLen);
  return std::string(reinterpret_cast<const char*>(out), static_cast<size_t>(n));
}

void fromHex(const char* hex, uint8_t* out) {
  for (int i = 0; hex[2 * i]; i++) {
    out[i] = static_cast<uint8_t>(std::stoi(std::string(hex + 2 * i, 2), nullptr, 16));
  }
}

TEST(Base32Decode, Rfc4648Vectors) {
  EXPECT_EQ(decode(""), "");
  EXPECT_EQ(decode("MY======"), "f");
  EXPECT_EQ(decode("MZXQ===="), "fo");
  EXPECT_EQ(decode("MZXW6==="), "foo");
  EXPECT_EQ(decode("MZXW6YQ="), "foob");
  EXPECT_EQ(decode("MZXW6YTB"), "fooba");
  EXPECT_EQ(decode("MZXW6YTBOI======"), "foobar");
}

TEST(Base32Decode, CaseSpacesAndDashesIgnored) {
  EXPECT_EQ(decode("mzxw6ytboi"), "foobar");
  EXPECT_EQ(decode("MZXW 6YTB-OI"), "foobar");
}

TEST(Base32Decode, LongSecretDecodesExactly) {
  // RFC 6238 SHA-1 test secret "12345678901234567890", 32 base32 characters: exercises the bit
  // buffer far beyond 32 bits of input.
  EXPECT_EQ(decode("GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ"), "12345678901234567890");
}

TEST(Base32Decode, StopsAtOutputLength) {
  uint8_t out[3] = {};
  EXPECT_EQ(TotpCore::base32Decode("MZXW6YTBOI", out, 3), 3);
  EXPECT_EQ(std::string(reinterpret_cast<const char*>(out), 3), "foo");
}

TEST(Truncate, Rfc4226Example) {
  uint8_t hmac[20];
  fromHex("1f8698690e02ca16618550ef7f19da8e945b555a", hmac);
  EXPECT_EQ(TotpCore::truncate(hmac, 6), 872921u);
}

TEST(Truncate, Rfc4226AppendixDVectors) {
  struct Vector {
    const char* hmac;
    uint32_t code;
  };
  const Vector vectors[] = {
      {"cc93cf18508d94934c64b65d8ba7667fb7cde4b0", 755224},
      {"75a48a19d4cbe100644e8ac1397eea747a2d33ab", 287082},
      {"0bacb7fa082fef30782211938bc1c5e70416ff44", 359152},
  };
  for (const auto& v : vectors) {
    uint8_t hmac[20];
    fromHex(v.hmac, hmac);
    EXPECT_EQ(TotpCore::truncate(hmac, 6), v.code) << v.hmac;
  }
}

TEST(Truncate, EightDigits) {
  uint8_t hmac[20];
  fromHex("cc93cf18508d94934c64b65d8ba7667fb7cde4b0", hmac);
  // 0x4c93cf18 = 1284755224
  EXPECT_EQ(TotpCore::truncate(hmac, 8), 84755224u);
}

TEST(CounterBytes, BigEndian) {
  uint8_t out[8];
  TotpCore::counterBytes(0x0102030405060708ULL, out);
  for (int i = 0; i < 8; i++) EXPECT_EQ(out[i], i + 1);
  // T for 2005-03-18 01:58:29 UTC with a 30 s step (RFC 6238 test time 1111111109).
  TotpCore::counterBytes(1111111109ULL / 30, out);
  // 37037036 = 0x023523EC
  EXPECT_EQ(out[7], 0xEC);
  EXPECT_EQ(out[6], 0x23);
  EXPECT_EQ(out[5], 0x35);
  EXPECT_EQ(out[4], 0x02);
  EXPECT_EQ(out[0], 0);
}

TEST(SanitizeParams, RepairsCorruptValues) {
  uint8_t digits = 0;
  uint8_t period = 0;
  EXPECT_TRUE(TotpCore::sanitizeParams(digits, period));
  EXPECT_EQ(digits, 6);
  EXPECT_EQ(period, 30);

  digits = 200;
  period = 60;
  EXPECT_TRUE(TotpCore::sanitizeParams(digits, period));
  EXPECT_EQ(digits, 6);
  EXPECT_EQ(period, 60);
}

TEST(SanitizeParams, KeepsValidValues) {
  uint8_t digits = 8;
  uint8_t period = 30;
  EXPECT_FALSE(TotpCore::sanitizeParams(digits, period));
  EXPECT_EQ(digits, 8);
  EXPECT_EQ(period, 30);
}

TEST(IsValidSecret, AcceptsGroupedBase32) {
  EXPECT_TRUE(TotpCore::isValidSecret("JBSWY3DPEHPK3PXP"));
  EXPECT_TRUE(TotpCore::isValidSecret("jbsw y3dp-ehpk 3pxp=="));
}

TEST(IsValidSecret, RejectsTyposAndShortKeys) {
  EXPECT_FALSE(TotpCore::isValidSecret(""));
  EXPECT_FALSE(TotpCore::isValidSecret("JBSWY3DPEHPK3PX"));    // 15 letters
  EXPECT_FALSE(TotpCore::isValidSecret("JBSWY3DPEHPK3PX0"));   // '0' is not base32
  EXPECT_FALSE(TotpCore::isValidSecret("JBSWY3DPEHPK3PX1"));   // '1' is not base32
  EXPECT_FALSE(TotpCore::isValidSecret("JBSWY3DP_EHPK3PXP"));  // stray symbol
}

TEST(ClockLooksValid, RejectsUnsetClock) {
  EXPECT_FALSE(TotpCore::clockLooksValid(0));
  EXPECT_FALSE(TotpCore::clockLooksValid(86400));
  EXPECT_TRUE(TotpCore::clockLooksValid(1700000000));
}

}  // namespace
