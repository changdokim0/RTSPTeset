#include <gtest/gtest.h>

#include "tester/recording_timeline.h"

using namespace tester;

using Ranges = std::vector<RecordedRange>;

TEST(RecordingTimeline, NormalizeSortsMergesAndDropsEmpty) {
  EXPECT_EQ(NormalizeRanges({{300, 400}, {100, 200}, {150, 250}, {500, 500}, {0, 50}, {700, 600}, {250, 260}}), (Ranges{{100, 260}, {300, 400}}));
  EXPECT_EQ(NormalizeRanges({{100, 200}, {205, 300}}), (Ranges{{100, 200}, {205, 300}}));
  EXPECT_EQ(NormalizeRanges({{100, 200}, {205, 300}}, 10), (Ranges{{100, 300}}));
  EXPECT_EQ(NormalizeRanges({{100, 400}, {200, 300}}), (Ranges{{100, 400}}));
  EXPECT_TRUE(NormalizeRanges({}).empty());
}

TEST(RecordingTimeline, Intersect) {
  EXPECT_EQ(IntersectRanges({{100, 200}, {300, 400}}, {{150, 350}}), (Ranges{{150, 200}, {300, 350}}));
  EXPECT_EQ(IntersectRanges({{150, 350}}, {{100, 200}, {300, 400}}), (Ranges{{150, 200}, {300, 350}}));
  EXPECT_TRUE(IntersectRanges({{100, 200}}, {{200, 300}}).empty());
  EXPECT_TRUE(IntersectRanges({{100, 200}}, {}).empty());
  EXPECT_EQ(IntersectRanges({{1, 1000}}, {{10, 20}, {30, 40}, {50, 60}}), (Ranges{{10, 20}, {30, 40}, {50, 60}}));
}

TEST(RecordingTimeline, CommonRangesSkipChannelsWithErrors) {
  std::vector<ChannelTimeline> c(3);
  c[0].ranges = {{100, 500}};
  c[1].ranges = {{200, 300}, {400, 600}};
  c[2].error = "HTTP 400";
  EXPECT_EQ(CommonRanges(c), (Ranges{{200, 300}, {400, 500}}));
  c[2].error.clear();
  EXPECT_TRUE(CommonRanges(c).empty());
  EXPECT_TRUE(CommonRanges({}).empty());
  EXPECT_EQ(CommonRanges({c[0]}), c[0].ranges);
}

TEST(RecordingTimeline, ContainsAndNearest) {
  const Ranges r = {{100, 200}, {300, 400}};
  EXPECT_TRUE(ContainsTime(r, 100));
  EXPECT_TRUE(ContainsTime(r, 199));
  EXPECT_FALSE(ContainsTime(r, 200));
  EXPECT_FALSE(ContainsTime(r, 250));
  EXPECT_EQ(NearestRecorded(r, 150), 150u);
  EXPECT_EQ(NearestRecorded(r, 240), 199u);
  EXPECT_EQ(NearestRecorded(r, 260), 300u);
  EXPECT_EQ(NearestRecorded(r, 50), 100u);
  EXPECT_EQ(NearestRecorded(r, 500), 399u);
  EXPECT_FALSE(NearestRecorded({}, 100));
}
