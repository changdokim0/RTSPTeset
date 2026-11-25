#include <gtest/gtest.h>

#include "test_helpers.h"
#include "tester/archive_analysis.h"
#include "tester/archive_file.h"

using namespace tester;
using testutil::Indexed;
using testutil::Video;

namespace {
bool HasIssue(const AnalysisReport& r, Severity s, const std::string& needle) {
  for (const auto& i : r.issues)
    if (i.severity == s && i.message.find(needle) != std::string::npos)
      return true;
  return false;
}
}  // namespace

TEST(Analysis, EmptyInput) {
  auto r = Analyze({});
  EXPECT_EQ(r.total, 0u);
  EXPECT_TRUE(r.issues.empty());
}

TEST(Analysis, CleanStreamHasNoIssues) {
  auto recs = Indexed({Video(1000, true), Video(1033, false), Video(1066, false), Video(1100, true), Video(1133, false),
                       testutil::Other(RecordKind::Audio, 1010), testutil::Other(RecordKind::Meta, 1020)});
  auto r = Analyze(recs);
  EXPECT_EQ(r.video, 5u);
  EXPECT_EQ(r.audio, 1u);
  EXPECT_EQ(r.meta, 1u);
  EXPECT_EQ(r.key_frames, 2u);
  ASSERT_EQ(r.gops.size(), 2u);
  EXPECT_EQ(r.gops[0].frame_count, 3u);
  EXPECT_EQ(r.gops[1].frame_count, 2u);
  EXPECT_EQ(r.min_gop, 2u);
  EXPECT_EQ(r.max_gop, 3u);
  EXPECT_NEAR(r.video_fps, 4 * 1000.0 / 133.0, 0.01);
  EXPECT_TRUE(r.issues.empty()) << r.issues.front().message;
}

TEST(Analysis, FirstFrameNotKey) {
  auto r = Analyze(Indexed({Video(1000, false), Video(1033, true)}));
  EXPECT_TRUE(HasIssue(r, Severity::Warning, "first video frame"));
}

TEST(Analysis, TimestampRegressionIsError) {
  auto r = Analyze(Indexed({Video(1000, true), Video(1033, false), Video(1010, false)}));
  EXPECT_TRUE(HasIssue(r, Severity::Error, "backwards by 23 ms"));
  EXPECT_EQ(r.issues.front().record_index, 2u);
}

TEST(Analysis, DuplicateAndGap) {
  AnalysisOptions opt;
  opt.gap_threshold_ms = 500;
  auto r = Analyze(Indexed({Video(1000, true), Video(1000, false), Video(2000, false)}), opt);
  EXPECT_TRUE(HasIssue(r, Severity::Warning, "duplicate"));
  EXPECT_TRUE(HasIssue(r, Severity::Warning, "gap of 1000 ms"));
}

TEST(Analysis, ResolutionAndCodecChange) {
  auto r = Analyze(Indexed({Video(1000, true), Video(1033, true, 1280, 720, Pnx::Media::VideoCodecType::H265)}));
  EXPECT_TRUE(HasIssue(r, Severity::Info, "resolution changed 1920x1080 -> 1280x720"));
  EXPECT_TRUE(HasIssue(r, Severity::Info, "codec changed H264 -> H265"));
}

TEST(Analysis, ZeroSizedPacketIsError) {
  auto r = Analyze(Indexed({Video(1000, true, 1920, 1080, Pnx::Media::VideoCodecType::H264, 0)}));
  EXPECT_TRUE(HasIssue(r, Severity::Error, "packet size is 0"));
}

TEST(DecodeChain, StartsAtPreviousKeyFrameAndSkipsNonVideo) {
  auto recs = Indexed({Video(1000, true), Video(1033, false), testutil::Other(RecordKind::Audio, 1040), Video(1066, true),
                       testutil::Other(RecordKind::Meta, 1070), Video(1100, false), Video(1133, false)});
  EXPECT_EQ(FindGopStart(recs, 6), 3u);
  EXPECT_EQ(DecodeChain(recs, 6), (std::vector<size_t>{3, 5, 6}));
  EXPECT_EQ(DecodeChain(recs, 1), (std::vector<size_t>{0, 1}));
  EXPECT_FALSE(FindGopStart(recs, 2));  // audio record
}

TEST(DecodeChain, NoKeyFrameMeansNoChain) {
  auto recs = Indexed({Video(1000, false), Video(1033, false)});
  EXPECT_TRUE(DecodeChain(recs, 1).empty());
}

TEST(FrameRecord, TsvRowContainsColumns) {
  auto r = Video(1760837129394ULL, true);
  r.index = 7;
  r.group_index = 2;
  std::string row = ToTsvRow(r, 33);
  EXPECT_EQ(row.rfind("7\t2\tVideo\tH264\tI\t1920x1080\t1000\t1760837129394\t33\t2025-10-19 01:25:29.394\t", 0), 0u) << row;
}

TEST(FrameRecord, HexDump) {
  const uint8_t data[] = {0x00, 0x00, 0x00, 0x01, 'A', 'B'};
  std::string dump = HexDump(data, sizeof(data));
  EXPECT_NE(dump.find("00 00 00 01 41 42"), std::string::npos) << dump;
  EXPECT_NE(dump.find("....AB"), std::string::npos) << dump;
  EXPECT_TRUE(HexDump(nullptr, 0).empty());
}
