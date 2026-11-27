#include <gtest/gtest.h>

#include "util/QrVersion.h"

namespace {

TEST(QrVersion, UsesByteModeCapacities) {
  // Regression: 79..114 bytes were put in a version 4 code (byte capacity 78).
  EXPECT_EQ(QrVersion::pick(0), 4);
  EXPECT_EQ(QrVersion::pick(78), 4);
  EXPECT_EQ(QrVersion::pick(79), 5);
  EXPECT_EQ(QrVersion::pick(114), 6);
  EXPECT_EQ(QrVersion::pick(271), 10);
  EXPECT_EQ(QrVersion::pick(272), 11);
}

TEST(QrVersion, CapsAtMaxVersion) {
  EXPECT_EQ(QrVersion::pick(QrVersion::maxPayload()), QrVersion::MAX_VERSION);
  EXPECT_EQ(QrVersion::pick(QrVersion::maxPayload() + 1), 0);
  EXPECT_EQ(QrVersion::maxPayload(), 1273u);
}

TEST(QrVersion, CapacityTableIsIncreasing) {
  EXPECT_EQ(QrVersion::BYTE_CAPACITY_LOW[0], 17u);
  EXPECT_EQ(QrVersion::BYTE_CAPACITY_LOW[39], 2953u);
  for (int v = 1; v < 40; v++) {
    EXPECT_GT(QrVersion::BYTE_CAPACITY_LOW[v], QrVersion::BYTE_CAPACITY_LOW[v - 1]) << "version " << v + 1;
  }
}

}  // namespace
