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

#include <algorithm>
#include <cmath>
#include <iostream>
#include <typeinfo>

#include "test_helpers.h"
#include "tester/archive_analysis.h"
#include "tester/archive_file.h"
#include "tester/archive_reader_session.h"
#include "tester/frame_decoder.h"
#include "tester/gpu_yuv_converter.h"
#include "tester/settings.h"
#include "tester/text_format.h"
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
  dec.SetMode(DecodeMode::Software, nullptr);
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

// Read contract (decided): Seek(Prev) positions at the frame at / before the requested time, so
// GetNextData right after it starts there - usually a P-frame, not the I-frame. The frames from the
// I-frame come from GetStreamGop(Target), see SeekPrevGopTargetThenNextPlaysEachFrameOnce.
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
  EXPECT_LE(first_video->timestamp_ms, env.time_ms);
}

// Seek(Prev) -> GetStreamGop(Target) -> GetNextData: the GOP runs from its I-frame up to the frame at /
// before the time, and GetNextData continues after that frame (none repeated, none skipped).
TEST(ArchiveReaderData, SeekPrevGopTargetThenNextPlaysEachFrameOnce) {
  REQUIRE_READER_ENV(env);
  ArchiveReaderSession s(env.config);
  ASSERT_TRUE(s.Seek(env.time_ms, false).ok);
  auto gop = s.GetGop(true);
  ASSERT_TRUE(gop.ok) << gop.message;
  std::vector<const FrameRecord*> video;
  for (const auto& rec : gop.records)
    if (rec.IsVideo())
      video.push_back(&rec);
  ASSERT_FALSE(video.empty());
  EXPECT_TRUE(video.front()->IsKeyFrame()) << "GetStreamGop(Target) does not start with the I-frame";
  EXPECT_LE(video.back()->timestamp_ms, env.time_ms);
  auto next = s.GetNext(ReadDataType::All, 3);
  ASSERT_TRUE(next.ok) << next.message;
  for (const auto& rec : next.records)
    if (rec.IsVideo()) {
      EXPECT_GT(rec.timestamp_ms, video.back()->timestamp_ms) << "GetNextData repeated the GOP's last frame";
      break;
    }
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

TEST(ArchiveReaderData, RecordTimeCoversRequestedTime) {
  REQUIRE_READER_ENV(env);
  ArchiveReaderSession s(env.config);
  const uint64_t hour = 3600ULL * 1000;
  auto r = s.RecordTime(env.time_ms - hour, env.time_ms + hour);
  ASSERT_TRUE(r.ok) << r.message;
  bool covered = false;
  for (const auto& t : r.ranges) {
    EXPECT_LE(t.begin_ms, t.end_ms) << t.drive << " " << t.profile;
    covered |= t.begin_ms <= env.time_ms && env.time_ms <= t.end_ms;
  }
  EXPECT_TRUE(covered) << "no recorded range contains ARCHIVE_TEST_TIME (" << r.ranges.size() << " ranges)";
}

TEST(ArchiveReaderData, ArchiveSizeIsPositiveAroundRequestedTime) {
  REQUIRE_READER_ENV(env);
  ArchiveReaderSession s(env.config);
  auto r = s.ArchiveSize(env.time_ms - 60'000, env.time_ms + 60'000);
  EXPECT_GT(r.size_bytes, 0u) << r.message;
  EXPECT_GT(r.recording_ms, 0u) << r.message;
  EXPECT_LE(r.recording_ms, 120'000u) << r.message;
}

TEST(ArchiveReaderData, GetPrevDataAfterSeekReturnsData) {
  REQUIRE_READER_ENV(env);
  ArchiveReaderSession s(env.config);
  ASSERT_TRUE(s.Seek(env.time_ms, false).ok);
  auto r = s.GetPrev(ReadDataType::Video);
  ASSERT_TRUE(r.ok) << r.message;
  ASSERT_FALSE(r.records.empty());
  for (const auto& rec : r.records)
    EXPECT_LE(rec.timestamp_ms, env.time_ms + 1000) << "GetPrevData returned data after the seek time";
}

namespace {
// ArchiveManager is a singleton with worker threads: join them once after all tests.
class ArchiveManagerEnvironment : public ::testing::Environment {
 public:
  void TearDown() override { ShutdownArchiveManager(); }
};
[[maybe_unused]] ::testing::Environment* const g_archive_manager_env = ::testing::AddGlobalTestEnvironment(new ArchiveManagerEnvironment);
}  // namespace

// HW path (D3D11VA + GPU shader) must produce the same picture as the SW path.
TEST(ArchiveFileData, HardwarePipelineMatchesSoftware) {
  REQUIRE_FILE_ENV(path);
  ArchiveFile file;
  ASSERT_TRUE(file.Load(path, Profile(), 0).ok);
  auto rep = Analyze(file.Records());
  ASSERT_FALSE(rep.gops.empty());
  const size_t target = rep.gops.front().start_record;  // first I-frame
  const auto& rec = file.Records()[target];
  if (!FrameDecoder::HasD3D11VA(rec.codec))
    GTEST_SKIP() << "no D3D11VA decoder for " << CodecName(rec.codec);

  ID3D11Device* device = nullptr;
  ID3D11DeviceContext* context = nullptr;
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                               &device, nullptr, &context)))
    GTEST_SKIP() << "no hardware D3D11 device with video support";

  std::vector<PacketView> chain;
  for (size_t i : file.DecodeChain(target))
    chain.push_back({PayloadData(file.Records()[i]), PayloadSize(file.Records()[i])});

  std::vector<uint8_t> hw_pixels;
  {
    FrameDecoder hw;
    hw.SetMode(DecodeMode::Hardware, device);
    DecodedImage img;
    std::string err;
    ASSERT_TRUE(hw.DecodeChain(rec.codec, chain, img, err)) << err;
    ASSERT_TRUE(img.fallback_reason.empty()) << "HW fell back to SW: " << img.fallback_reason;
    ASSERT_TRUE(img.hardware);
    ASSERT_NE(img.gpu.texture, nullptr);
    EXPECT_TRUE(img.gpu.format == DXGI_FORMAT_NV12 || img.gpu.format == DXGI_FORMAT_P010);
    EXPECT_EQ(img.width, rec.width);
    EXPECT_EQ(img.height, rec.height);

    GpuYuvConverter conv;
    ASSERT_TRUE(conv.Convert(device, context, img.gpu, err)) << err;
    ASSERT_TRUE(conv.ReadBack(device, context, hw_pixels));
    EXPECT_EQ(conv.Width(), rec.width & ~1);
  }

  FrameDecoder sw;
  sw.SetMode(DecodeMode::Software, nullptr);
  DecodedImage simg;
  std::string err;
  ASSERT_TRUE(sw.DecodeChain(rec.codec, chain, simg, err)) << err;
  ASSERT_FALSE(simg.hardware);

  // Compare the overlapping area (HW output is cropped to even size).
  const int w = std::min(simg.width, rec.width & ~1);
  const int h = std::min(simg.height, rec.height & ~1);
  const int hw_w = rec.width & ~1;
  double sum = 0;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
      for (int c = 0; c < 3; ++c)
        sum += std::abs(int(hw_pixels[(size_t(y) * hw_w + x) * 4 + c]) - int(simg.bgra[(size_t(y) * simg.width + x) * 4 + c]));
  const double mean_abs_diff = sum / (double(w) * h * 3);
  // Decoders and chroma filtering differ slightly; colors must match closely.
  EXPECT_LT(mean_abs_diff, 4.0) << "mean |HW - SW| per channel";
  RecordProperty("mean_abs_diff", std::to_string(mean_abs_diff));
  std::cout << "  HW vs SW mean abs diff per channel: " << mean_abs_diff << "\n";

  context->Release();
  device->Release();
}

// Real metadata payloads must be recognized and pretty-printed stably.
TEST(ArchiveFileData, MetaPayloadsPrettyPrint) {
  REQUIRE_FILE_ENV(path);
  ArchiveFile file;
  ASSERT_TRUE(file.Load(path, Profile(), 0).ok);
  size_t meta = 0, structured = 0;
  std::string sample;
  for (const auto& r : file.Records()) {
    if (r.kind != RecordKind::Meta)
      continue;
    ++meta;
    const std::string raw = PayloadText(r);
    TextKind kind;
    const std::string pretty = PrettyFormat(raw, &kind);
    if (kind == TextKind::Plain)
      continue;
    ++structured;
    ASSERT_EQ(PrettyFormat(pretty), pretty) << "not idempotent at record " << r.index;
    if (sample.empty())
      sample = pretty.substr(0, 600);
  }
  if (meta == 0)
    GTEST_SKIP() << "file has no metadata records";
  EXPECT_GT(structured, 0u) << meta << " meta records, none recognized as XML/JSON";
  std::cout << "  meta records: " << meta << ", XML/JSON: " << structured << "\n--- sample ---\n" << sample << "\n--------------\n";
}

// Every read call must report failure instead of throwing, also after a failed Seek or with
// a wrong configuration (the UI runs these on a worker thread).
// The session never lets an exception escape (checked here too); an exception thrown inside
// archive_manager is reported in ReadResult::exception and fails this test as a module finding.
TEST(ArchiveReaderData, NoCallThrowsEvenAfterFailedSeek) {
  REQUIRE_READER_ENV(env);
  ArchiveReaderSession s(env.config);
  auto run = [](const char* name, auto&& fn) {
    try {
      ReadResult r = fn();
      std::cout << "  " << name << ": ok=" << r.ok << " " << r.message << "\n";
      EXPECT_TRUE(r.exception.empty()) << "archive_manager threw inside " << name << ": " << r.exception;
    } catch (const std::exception& e) {
      ADD_FAILURE() << "session let an exception escape from " << name << ": " << typeid(e).name() << ": " << e.what();
    } catch (...) {
      ADD_FAILURE() << "session let a non-std exception escape from " << name;
    }
  };
  const uint64_t t = env.time_ms;
  run("Seek prev", [&] { return s.Seek(t, false); });
  run("GetNextData", [&] { return s.GetNext(ReadDataType::All, 3); });
  run("GetPrevData", [&] { return s.GetPrev(ReadDataType::Video); });
  run("GetStreamGop", [&] { return s.GetGop(false); });
  run("GetStreamChunk", [&] { return s.GetChunk(true); });
  run("Seek next", [&] { return s.Seek(t, true); });
  run("GetNextData", [&] { return s.GetNext(ReadDataType::Video, 3); });
  run("GetPrevData", [&] { return s.GetPrev(ReadDataType::All); });
  run("Seek+Read", [&] { return s.SeekAndRead(t, true, 30); });
  run("GetRecordTime", [&] { return s.RecordTime(t - 3600000, t + 3600000); });
  run("GetArchiveSize", [&] { return s.ArchiveSize(t - 60000, t + 60000); });
  run("NearestFiles", [&] { return s.NearestFiles(t, false, true); });
  run("OpenFile(missing)", [&] { return s.OpenFile("Z:/no/such/file.dat", t); });
}

// A Seek after the end of the recording fails, suggests the nearest earlier recording, and
// seeking to that suggestion returns frames.
TEST(ArchiveReaderData, FailedSeekSuggestsNearestRecording) {
  REQUIRE_READER_ENV(env);
  ArchiveReaderSession s(env.config);
  const uint64_t now = NowEpochMs();
  auto r = s.Seek(now, true);  // nothing is recorded "now"
  ASSERT_FALSE(r.ok);
  EXPECT_FALSE(r.hint.empty());
  ASSERT_GT(r.suggest_prev_ms, 0u) << r.hint;
  EXPECT_LE(r.suggest_prev_ms, now);
  auto rr = s.SeekAndRead(r.suggest_prev_ms, true, 10);
  ASSERT_TRUE(rr.ok) << rr.message;
  EXPECT_FALSE(rr.records.empty());
}

// After a Seek into the middle of a GOP, GetNextData starts with P-frames. The session attaches the
// frames from the I-frame (decode_prefix) so those P-frames can still be decoded.
TEST(ArchiveReaderData, PFramesAfterSeekAreDecodableWithPrefix) {
  REQUIRE_READER_ENV(env);
  ArchiveReaderSession s(env.config);
  ASSERT_TRUE(s.Seek(env.time_ms, true).ok);
  auto r = s.GetNext(ReadDataType::Video, 5);
  ASSERT_TRUE(r.ok) << r.message;
  const FrameRecord* first = nullptr;
  for (const auto& rec : r.records)
    if (rec.IsVideo()) {
      first = &rec;
      break;
    }
  ASSERT_NE(first, nullptr);
  if (first->IsKeyFrame()) {
    EXPECT_TRUE(r.decode_prefix.empty());
    GTEST_SKIP() << "seek landed on an I-frame; nothing to prefix at this time";
  }
  ASSERT_FALSE(r.decode_prefix.empty()) << "P-frame first but no decode prefix was attached";
  EXPECT_TRUE(r.decode_prefix.front().IsKeyFrame());
  for (const auto& p : r.decode_prefix)
    EXPECT_LT(p.timestamp_ms, first->timestamp_ms);

  std::vector<FrameRecord> all = r.decode_prefix;
  all.insert(all.end(), r.records.begin(), r.records.end());
  size_t target = all.size();
  for (size_t i = all.size(); i-- > 0;)
    if (all[i].IsVideo()) {
      target = i;
      break;
    }
  ASSERT_LT(target, all.size());
  auto chain = DecodeChain(all, target);
  ASSERT_FALSE(chain.empty()) << "no I-frame reachable from the last frame";
  if (!FrameDecoder::IsSupported(all[target].codec))
    GTEST_SKIP() << "codec not supported by this FFmpeg build";
  std::vector<PacketView> packets;
  for (size_t i : chain)
    packets.push_back({PayloadData(all[i]), PayloadSize(all[i])});
  FrameDecoder dec;
  dec.SetMode(DecodeMode::Software, nullptr);
  DecodedImage img;
  std::string err;
  ASSERT_TRUE(dec.DecodeChain(all[target].codec, packets, img, err)) << err;
  EXPECT_TRUE(err.empty()) << err;
  EXPECT_EQ(img.width, all[target].width);
  std::cout << "  first record " << FrameTypeName(first->frame_type) << ", prefix " << r.decode_prefix.size() << " frame(s), decoded chain "
            << chain.size() << "\n";
}

// Seek(Prev) followed by GetNextData must continue forward in time across GOP boundaries.
// (Found with the player: after the GOP of the seek, data jumped back to the start of the hour.)
TEST(ArchiveReaderData, SeekPrevThenReadIsConsistent) {
  REQUIRE_READER_ENV(env);
  ArchiveReaderSession s(env.config);
  auto r = s.SeekAndRead(env.time_ms, false, 300);
  ASSERT_TRUE(r.ok) << r.message;
  ASSERT_FALSE(r.records.empty());
  auto rep = Analyze(r.records);
  EXPECT_EQ(rep.CountIssues(Severity::Error), 0u) << IssuesText(rep, Severity::Error);
}

// GetPrevData must keep walking back GOP by GOP, also when the walk starts at a GOP boundary.
// (Found with the player: starting at some I-frames it returned one GOP and then null.)
// Checks the I-frames of the next few GOPs after ARCHIVE_TEST_TIME as starting points.
TEST(ArchiveReaderData, GetPrevDataWalksBackFromGopStart) {
  REQUIRE_READER_ENV(env);
  std::vector<uint64_t> starts;
  {
    ArchiveReaderSession s(env.config);
    auto r = s.SeekAndRead(env.time_ms, true, 400);
    for (const auto& rec : r.records)
      if (rec.IsKeyFrame() && starts.size() < 5)
        starts.push_back(rec.timestamp_ms);
  }
  ASSERT_FALSE(starts.empty());
  for (uint64_t start : starts) {
    ArchiveReaderSession s(env.config);
    ASSERT_TRUE(s.Seek(start, false).ok);
    auto g = s.GetGop(false);
    ASSERT_TRUE(g.ok) << g.message;
    uint64_t lowest = UINT64_MAX;
    for (const auto& rec : g.records)
      if (rec.IsVideo())
        lowest = std::min(lowest, rec.timestamp_ms);
    for (int i = 0; i < 3; ++i) {
      auto r = s.GetPrev(ReadDataType::Video);
      EXPECT_TRUE(r.ok) << "start " << start << " (" << FormatLocal(start) << "): GetPrevData #" << (i + 1) << " returned null";
      if (!r.ok)
        break;
      uint64_t lo = UINT64_MAX, hi = 0;
      for (const auto& rec : r.records)
        if (rec.IsVideo()) {
          lo = std::min(lo, rec.timestamp_ms);
          hi = std::max(hi, rec.timestamp_ms);
        }
      EXPECT_LT(hi, lowest) << "start " << start << ": GetPrevData #" << (i + 1) << " did not go back";
      EXPECT_LT(lowest - hi, 1000u) << "start " << start << ": GetPrevData #" << (i + 1) << " skipped data";
      lowest = lo;
    }
  }
}
