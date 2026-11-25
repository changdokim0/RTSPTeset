#include <gtest/gtest.h>

#include "tester/time_util.h"

using namespace tester;

TEST(TimeUtil, ParsesEpochMilliseconds) {
  EXPECT_EQ(ParseTime("1760837129394"), 1760837129394ULL);
  EXPECT_EQ(ParseTime("  1760837129394  "), 1760837129394ULL);
}

TEST(TimeUtil, TenDigitsAreSeconds) { EXPECT_EQ(ParseTime("1760837129"), 1760837129000ULL); }

TEST(TimeUtil, ParsesUtcDateTime) {
  EXPECT_EQ(ParseTime("1970-01-01 00:00:01Z"), 1000ULL);
  EXPECT_EQ(ParseTime("1970-01-01T00:00:01.5Z"), 1500ULL);
  EXPECT_EQ(ParseTime("2025-10-19 01:25:29.394Z"), 1760837129394ULL);
}

TEST(TimeUtil, RejectsGarbage) {
  EXPECT_FALSE(ParseTime(""));
  EXPECT_FALSE(ParseTime("abc"));
  EXPECT_FALSE(ParseTime("2025-13-01 00:00:00"));
  EXPECT_FALSE(ParseTime("2025-10-19"));
  EXPECT_FALSE(ParseTime("12345678901234567890123"));
}

TEST(TimeUtil, FormatsUtc) {
  EXPECT_EQ(FormatUtc(0), "1970-01-01 00:00:00.000");
  EXPECT_EQ(FormatUtc(1760837129394ULL), "2025-10-19 01:25:29.394");
}

TEST(TimeUtil, LocalRoundTrip) {
  const uint64_t t = 1760837129394ULL;
  EXPECT_EQ(ParseTime(FormatLocal(t)), t);
}

TEST(TimeUtil, Utf8WideRoundTrip) {
  const std::string s = "D:\\녹화\\테스트.dat";
  EXPECT_EQ(WideToUtf8(Utf8ToWide(s)), s);
}
