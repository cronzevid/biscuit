#include <gtest/gtest.h>

#include "util/ApChannel.h"

using apchannel::Range;

TEST(ApChannel, RangeFromCountry) {
  const Range world = apchannel::rangeFor(1, 11);  // "01" world-safe
  EXPECT_EQ(world.first, 1);
  EXPECT_EQ(world.last, 11);
  const Range jp = apchannel::rangeFor(1, 14);
  EXPECT_EQ(jp.last, 14);
  const Range bogus = apchannel::rangeFor(0, 40);  // clamped to the 2.4 GHz band
  EXPECT_EQ(bogus.first, 1);
  EXPECT_EQ(bogus.last, 14);
  const Range empty = apchannel::rangeFor(5, 0);
  EXPECT_EQ(empty.first, 5);
  EXPECT_EQ(empty.last, 5);
}

TEST(ApChannel, AllowedRespectsRegion) {
  const Range eu = apchannel::rangeFor(1, 13);
  EXPECT_FALSE(apchannel::allowed(eu, 0));
  EXPECT_TRUE(apchannel::allowed(eu, 1));
  EXPECT_TRUE(apchannel::allowed(eu, 13));
  EXPECT_FALSE(apchannel::allowed(eu, 14));
  EXPECT_FALSE(apchannel::allowed(apchannel::rangeFor(1, 11), 12));
}

TEST(ApChannel, StepWrapsAndSnaps) {
  const Range r = apchannel::rangeFor(1, 11);
  EXPECT_EQ(apchannel::step(r, 1, +1), 2);
  EXPECT_EQ(apchannel::step(r, 11, +1), 1);
  EXPECT_EQ(apchannel::step(r, 1, -1), 11);
  EXPECT_EQ(apchannel::step(r, 13, +1), 1);
  EXPECT_EQ(apchannel::step(r, 13, -1), 11);
  EXPECT_EQ(apchannel::step(r, 6, 0), 6);
}

TEST(ApChannel, SwitchTimeout) {
  EXPECT_EQ(apchannel::switchTimeoutMs(3, 100), 1307u);
  EXPECT_EQ(apchannel::switchTimeoutMs(0, 0), 1307u);  // driver defaults
  EXPECT_EQ(apchannel::switchTimeoutMs(10, 1000), 11240u);
}
