#include <gtest/gtest.h>

#include <set>
#include <string>

#include "util/BarcodeTables.h"

namespace {

std::string row(const uint8_t (&p)[6]) {
  std::string s;
  for (const uint8_t w : p) s += static_cast<char>('0' + w);
  return s;
}

TEST(Code128, EverySymbolIsElevenModulesWide) {
  // Regression: symbols 36-41 (D..I) and 92-102 were 10 or 12 modules wide.
  for (int i = 0; i < 107; i++) {
    int sum = 0;
    for (const uint8_t w : CODE128_PATTERNS[i]) {
      EXPECT_GE(w, 1) << "symbol " << i;
      EXPECT_LE(w, 4) << "symbol " << i;
      sum += w;
    }
    EXPECT_EQ(sum, 11) << "symbol " << i << " = " << row(CODE128_PATTERNS[i]);
  }
}

TEST(Code128, BarModulesHaveEvenParity) {
  for (int i = 0; i < 106; i++) {
    const auto& p = CODE128_PATTERNS[i];
    EXPECT_EQ((p[0] + p[2] + p[4]) % 2, 0) << "symbol " << i << " = " << row(p);
  }
}

TEST(Code128, SymbolsAreUnique) {
  std::set<std::string> seen;
  for (int i = 0; i < 107; i++) {
    EXPECT_TRUE(seen.insert(row(CODE128_PATTERNS[i])).second) << "duplicate symbol " << i;
  }
}

TEST(Code128, KnownSymbols) {
  EXPECT_EQ(row(CODE128_PATTERNS[0]), "212222");    // space
  EXPECT_EQ(row(CODE128_PATTERNS[36]), "112313");   // 'D'
  EXPECT_EQ(row(CODE128_PATTERNS[41]), "231311");   // 'I'
  EXPECT_EQ(row(CODE128_PATTERNS[94]), "131141");   // '~'
  EXPECT_EQ(row(CODE128_PATTERNS[104]), "211214");  // Start B
  EXPECT_EQ(row(CODE128_PATTERNS[106]), "233111");  // Stop (+ trailing 2-module bar)
}

TEST(Code39, ThreeOfNineElementsAreWide) {
  constexpr int count = sizeof(CODE39_PATTERNS) / sizeof(CODE39_PATTERNS[0]);
  ASSERT_EQ(count, static_cast<int>(sizeof(CODE39_CHARS) - 1));
  std::set<uint16_t> seen;
  for (int i = 0; i < count; i++) {
    EXPECT_EQ(__builtin_popcount(CODE39_PATTERNS[i]), 3) << "char " << CODE39_CHARS[i];
    EXPECT_LT(CODE39_PATTERNS[i], 1u << 9) << "char " << CODE39_CHARS[i];
    EXPECT_TRUE(seen.insert(CODE39_PATTERNS[i]).second) << "duplicate " << CODE39_CHARS[i];
  }
  EXPECT_EQ(__builtin_popcount(CODE39_STAR), 3);
  EXPECT_EQ(seen.count(CODE39_STAR), 0u);
}

uint8_t reverse7(uint8_t v) {
  uint8_t r = 0;
  for (int i = 0; i < 7; i++) {
    r = static_cast<uint8_t>((r << 1) | (v & 1));
    v >>= 1;
  }
  return r;
}

TEST(Ean13, CodeSetsAreConsistent) {
  for (int d = 0; d < 10; d++) {
    // R is the complement of L; G is R mirrored.
    EXPECT_EQ(EAN13_R[d], static_cast<uint8_t>(~EAN13_L[d] & 0x7F)) << d;
    EXPECT_EQ(EAN13_G[d], reverse7(EAN13_R[d])) << d;
    // L codes start with a space and end with a bar; each code has two bars and two spaces.
    EXPECT_EQ(EAN13_L[d] & 0x40, 0) << d;
    EXPECT_EQ(EAN13_L[d] & 0x01, 1) << d;
  }
}

TEST(Ean13, ParityTable) {
  const uint8_t expected[10] = {0b000000, 0b001011, 0b001101, 0b001110, 0b010011,
                                0b011001, 0b011100, 0b010101, 0b010110, 0b011010};
  for (int d = 0; d < 10; d++) EXPECT_EQ(EAN13_PARITY[d], expected[d]) << d;
}

}  // namespace
