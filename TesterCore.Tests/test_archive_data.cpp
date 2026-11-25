// Regression tests against real archive data. They are skipped unless the
// environment variables below are set, so the suite also runs on machines without data.
//
//   ARCHIVE_TEST_FILE     path to one .dat file                  (ArchiveFile tests)
//   ARCHIVE_TEST_BASE     ReaderWorker base directory            (Reader tests)
//   ARCHIVE_TEST_DRIVES   comma separated drives, e.g. "E:,F:"
//   ARCHIVE_TEST_CHANNEL  channel / session id
//   ARCHIVE_TEST_TIME     a time that has recordings (epoch ms or "YYYY-MM-DD HH:MM:SS")
//   ARCHIVE_TEST_PROFILE  optional, MediaProfile value (default 1 = primary)

#include <gtest/gtest.h>

#include "test_helpers.h"
#include "tester/archive_analysis.h"
#include "tester/archive_file.h"
#include "tester/archive_reader_session.h"
#include "tester/frame_decoder.h"
#include "tester/settings.h"
#include "tester/time_util.h"

using namespace tester;
using testutil::Env;

namespace {

int Profile() {
  std::string p = Env("ARCHIVE_TEST_PROFILE");
  return p.empty() ? 1 : std::stoi(p);
}

std::string IssuesText(const AnalysisReport& r, Severity s) {
  std::string out;
  for (const auto& i : r.issues)
    if (i.severity == s)
      out += "  #" + std::to_string(i.record_index) + ": " + i.message + "\n";
  return out;
}

struct ReaderEnv {
  ReaderConfig config;
  uint64_t time_ms = 0;
};

std::optional<ReaderEnv> LoadReaderEnv() {
  ReaderEnv e;
  e.config.base_directory = Env("ARCHIVE_TEST_BASE");
  e.config.drives = SplitList(Env("ARCHIVE_TEST_DRIVES"));
  e.config.channel_id = Env("ARCHIVE_TEST_CHANNEL");
  e.config.profile = Profile();
  auto t = ParseTime(Env("ARCHIVE_TEST_TIME"));
  if (e.config.base_directory.empty() || e.config.drives.empty() || e.config.channel_id.empty() || !t)
    return std::nullopt;
  e.time_ms = *t;
  return e;
}

#define REQUIRE_FILE_ENV(var)                                     \
  const std::string var = Env("ARCHIVE_TEST_FILE");               \
  if (var.empty())                                                \
  GTEST_SKIP() << "set ARCHIVE_TEST_FILE to run this test"

#define REQUIRE_READER_ENV(var)                                                                     \
  auto var##_opt = LoadReaderEnv();                                                                 \
  if (!var##_opt)                                                                                   \
    GTEST_SKIP() << "set ARCHIVE_TEST_BASE/DRIVES/CHANNEL/TIME to run this test";                   \
  const ReaderEnv& var = *var##_opt

}  // namespace

TEST(ArchiveFileData, LoadsAndPassesChecks) {
  REQUIRE_FILE_ENV(path);
  ArchiveFile file;
  auto res = file.Load(path, Profile(), 0);
  ASSERT_TRUE(res.ok) << res.message;
  ASSERT_FALSE(file.Empty());

  auto rep = Analyze(file.Records());
  EXPECT_GT(rep.video, 0u);
  EXPECT_GT(rep.key_frames, 0u);
  EXPECT_EQ(rep.CountIssues(Severity::Error), 0u) << IssuesText(rep, Severity::Error);
  for (const auto& r : file.Records())
    ASSERT_EQ(PayloadSize(r), r.packet_size) << "payload size mismatch at record " << r.index;
}

TEST(ArchiveFileData, DecodesLastFrameOfFirstGop) {
  REQUIRE_FILE_ENV(path);
  ArchiveFile file;
  ASSERT_TRUE(file.Load(path, Profile(), 0).ok);
  auto rep = Analyze(file.Records());
  ASSERT_FALSE(rep.gops.empty());
  const auto& gop = rep.gops.front();
  // last video record of the first GOP
  size_t target = gop.start_record;
  for (size_t i = gop.start_record; i < file.Records().size(); ++i) {
    const auto& r = file.Records()[i];
    if (r.IsVideo()) {
      if (r.IsKeyFrame() && i != gop.start_record)
        break;
      target = i;
    }
  }
  const auto& rec = file.Records()[target];
  if (!FrameDecoder::IsSupported(rec.codec))
    GTEST_SKIP() << "codec not supported by FFmpeg build: " << CodecName(rec.codec);
  std::vector<PacketView> chain;
  for (size_t i : file.DecodeChain(target))
    chain.push_back({PayloadData(file.Records()[i]), PayloadSize(file.Records()[i])});

  FrameDecoder dec;
  dec.SetHardwareEnabled(false);
  DecodedImage img;
  std::string err;
  ASSERT_TRUE(dec.DecodeChain(rec.codec, chain, img, err)) << err;
  EXPECT_TRUE(err.empty()) << err;
  EXPECT_EQ(img.width, rec.width);
  EXPECT_EQ(img.height, rec.height);
  EXPECT_EQ(img.bgra.size(), static_cast<size_t>(img.width) * img.height * 4);
}

TEST(ArchiveReaderData, SeekNextThenReadIsConsistent) {
  REQUIRE_READER_ENV(env);
  ArchiveReaderSession s(env.config);
  auto r = s.SeekAndRead(env.time_ms, true, 300);
  ASSERT_TRUE(r.ok) << r.message;
  ASSERT_FALSE(r.records.empty()) << r.message;
  auto rep = Analyze(r.records);
  EXPECT_GT(rep.video, 0u);
  EXPECT_EQ(rep.CountIssues(Severity::Error), 0u) << IssuesText(rep, Severity::Error);
}

TEST(ArchiveReaderData, SeekPrevStartsAtOrBeforeRequestedTime) {
  REQUIRE_READER_ENV(env);
  ArchiveReaderSession s(env.config);
  auto r = s.SeekAndRead(env.time_ms, false, 60);
  ASSERT_TRUE(r.ok) << r.message;
  const FrameRecord* first_video = nullptr;
  for (const auto& rec : r.records)
    if (rec.IsVideo()) {
      first_video = &rec;
      break;
    }
  ASSERT_NE(first_video, nullptr);
  // archive_define.h: kArchiveReadPrev = GOP containing the I-frame before the request time.
  EXPECT_TRUE(first_video->IsKeyFrame());
  EXPECT_LE(first_video->timestamp_ms, env.time_ms);
}

TEST(ArchiveReaderData, GopFullStartsWithKeyFrame) {
  REQUIRE_READER_ENV(env);
  ArchiveReaderSession s(env.config);
  ASSERT_TRUE(s.Seek(env.time_ms, false).ok);
  auto r = s.GetGop(false);
  ASSERT_TRUE(r.ok) << r.message;
  const FrameRecord* first_video = nullptr;
  for (const auto& rec : r.records)
    if (rec.IsVideo()) {
      first_video = &rec;
      break;
    }
  ASSERT_NE(first_video, nullptr);
  EXPECT_TRUE(first_video->IsKeyFrame());
  EXPECT_LE(r.chunk_begin_ms, r.chunk_end_ms);
}

TEST(ArchiveReaderData, NearestFilesFound) {
  REQUIRE_READER_ENV(env);
  ArchiveReaderSession s(env.config);
  auto r = s.NearestFiles(env.time_ms, false, true);
  EXPECT_TRUE(r.ok) << r.message;
}
