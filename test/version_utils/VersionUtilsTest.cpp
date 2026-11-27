#include <gtest/gtest.h>

#include "util/VersionUtils.h"

namespace {

using VersionUtils::isNewer;

TEST(VersionParse, AcceptsTagsAndBuildSuffixes) {
  VersionUtils::Version v;
  ASSERT_TRUE(VersionUtils::parse("v0.2.0", v));
  EXPECT_EQ(v.major, 0);
  EXPECT_EQ(v.minor, 2);
  EXPECT_EQ(v.patch, 0);
  ASSERT_TRUE(VersionUtils::parse("1.10.3-rc+abc123", v));
  EXPECT_EQ(v.minor, 10);
  EXPECT_EQ(v.patch, 3);
  ASSERT_TRUE(VersionUtils::parse("V2.0.1", v));
  EXPECT_EQ(v.major, 2);
}

TEST(VersionParse, RejectsMalformed) {
  VersionUtils::Version v;
  EXPECT_FALSE(VersionUtils::parse(nullptr, v));
  EXPECT_FALSE(VersionUtils::parse("", v));
  EXPECT_FALSE(VersionUtils::parse("latest", v));
  EXPECT_FALSE(VersionUtils::parse("1.2", v));
  EXPECT_FALSE(VersionUtils::parse("vv1.2.3", v));
}

TEST(VersionIsNewer, VPrefixedTagsCompareNumerically) {
  // Regression: "v0.2.0" did not parse and the comparison used uninitialised values.
  EXPECT_TRUE(isNewer("v0.2.0", "0.1.0"));
  EXPECT_FALSE(isNewer("v0.1.0", "0.1.0"));
  EXPECT_FALSE(isNewer("v0.0.9", "0.1.0"));
}

TEST(VersionIsNewer, ComparesEachSegment) {
  EXPECT_TRUE(isNewer("1.0.0", "0.9.9"));
  EXPECT_TRUE(isNewer("0.10.0", "0.9.0"));
  EXPECT_TRUE(isNewer("0.1.10", "0.1.9"));
  EXPECT_FALSE(isNewer("0.9.0", "0.10.0"));
  EXPECT_FALSE(isNewer("0.1.0", "1.0.0"));
}

TEST(VersionIsNewer, ReleaseCandidates) {
  EXPECT_TRUE(isNewer("v0.1.0", "0.1.0-rc+abc"));
  EXPECT_FALSE(isNewer("v0.1.0-rc", "0.1.0-rc+abc"));
  EXPECT_FALSE(isNewer("v0.1.0-rc", "0.1.0"));
}

TEST(VersionIsNewer, BuildSuffixesOnCurrent) {
  EXPECT_FALSE(isNewer("v0.1.0", "0.1.0-slim"));
  EXPECT_TRUE(isNewer("v0.1.1", "0.1.0-master-bb2ea42"));
}

TEST(VersionIsNewer, UnparseableInputs) {
  EXPECT_FALSE(isNewer("nightly", "0.1.0"));
  EXPECT_FALSE(isNewer(nullptr, "0.1.0"));
  EXPECT_TRUE(isNewer("v0.1.0", "dev"));
}

}  // namespace
