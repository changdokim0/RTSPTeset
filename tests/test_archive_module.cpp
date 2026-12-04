// archive_manager read-path tests on synthetic recordings (tests/archive_fixture.h).
// They run everywhere (no archive data needed) and pin down module behaviour found with the tester.

#include <gtest/gtest.h>

#include <algorithm>
#include <optional>

#include "archive_fixture.h"
#include "archive_manager.h"
#include "tester/archive_reader_session.h"
#include "tester/time_util.h"

using testfx::ArchiveFixture;
using testfx::Gop;
using testfx::Utc;

namespace {

struct Item {
  int type = 0;  // ArchiveType: kArchiveTypeFrameVideo / kArchiveTypeAudio / kArchiveTypeMeta
  uint64_t ts = 0;
  bool key = false;
};

std::vector<Item> ChunkItems(const std::shared_ptr<ArchiveChunkBuffer>& chunk) {
  std::vector<Item> out;
  if (!chunk)
    return out;
  for (auto b = chunk->PopQueue(); b != nullptr; b = chunk->PopQueue()) {
    Item it{b->archive_type, b->timestamp_msec, false};
    if (auto v = std::dynamic_pointer_cast<VideoData>(b))
      it.key = v->archive_header.frameType == Pnx::Media::VideoFrameType::I_FRAME;
    out.push_back(it);
  }
  return out;
}

std::vector<uint64_t> VideoTimes(const std::vector<Item>& items) {
  std::vector<uint64_t> out;
  for (const auto& it : items)
    if (it.type == kArchiveTypeFrameVideo)
      out.push_back(it.ts);
  return out;
}

std::string Fmt(uint64_t ms) { return tester::FormatUtc(ms); }

// The ArchiveManager read API on one ReaderObject.
class Api {
 public:
  explicit Api(const tester::ReaderConfig& cfg) : cfg_(cfg), am_(tester::AcquireArchiveManagerFor(cfg)) {}

  bool Seek(uint64_t t, bool next) {
    ro_ = std::make_shared<ReaderObject>(MediaProfile(cfg_.profile));
    PnxMediaTime pt;
    pt.FromMilliSeconds(t);
    return am_->Seek(cfg_.channel_id, pt, next ? kArchiveReadNext : kArchiveReadPrev, ro_);
  }
  std::optional<std::vector<Item>> Next() {
    auto g = am_->GetNextData(ro_, cseq_++, kArchiveTypeNone);
    if (!g)
      return std::nullopt;
    std::vector<Item> out;
    while (g->GetNumber() > 0) {
      auto d = g->PopFront();
      if (!d)
        continue;
      Item it;
      it.ts = d->time_info.ToMilliSeconds();
      switch (d->type) {
        case Pnx::Media::MediaType::Video: {
          it.type = kArchiveTypeFrameVideo;
          auto v = std::dynamic_pointer_cast<Pnx::Media::VideoSourceFrame>(d->data);
          it.key = v && v->frameType == Pnx::Media::VideoFrameType::I_FRAME;
          break;
        }
        case Pnx::Media::MediaType::Audio: it.type = kArchiveTypeAudio; break;
        case Pnx::Media::MediaType::MetaData: it.type = kArchiveTypeMeta; break;
        default: continue;
      }
      out.push_back(it);
    }
    return out;
  }
  std::optional<std::vector<Item>> Prev() {
    auto chunk = std::dynamic_pointer_cast<ArchiveChunkBuffer>(am_->GetPrevData(ro_, kArchiveTypeFrameVideo));
    if (!chunk)
      return std::nullopt;
    return ChunkItems(chunk);
  }
  std::vector<Item> Gop(bool target) { return ChunkItems(am_->GetStreamGop(target ? kArchiveChunkReadTarget : kArchiveChunkReadFull, ro_)); }

  // Video timestamps of up to `calls` GetNextData calls (stops at the first null).
  std::vector<uint64_t> ReadForward(int calls) {
    std::vector<uint64_t> out;
    for (int i = 0; i < calls; ++i) {
      auto items = Next();
      if (!items)
        break;
      for (uint64_t t : VideoTimes(*items))
        out.push_back(t);
    }
    return out;
  }

  ArchiveManager* Am() { return am_; }

 private:
  tester::ReaderConfig cfg_;
  ArchiveManager* am_;
  std::shared_ptr<ReaderObject> ro_;
  unsigned char cseq_ = 0;
};

// Timestamps must strictly increase; reports the first violation.
::testing::AssertionResult StrictlyIncreasing(const std::vector<uint64_t>& v) {
  for (size_t i = 1; i < v.size(); ++i)
    if (v[i] <= v[i - 1])
      return ::testing::AssertionFailure() << "frame " << i << ": " << Fmt(v[i]) << " after " << Fmt(v[i - 1]);
  return ::testing::AssertionSuccess();
}

bool Contains(const std::vector<uint64_t>& v, uint64_t t) { return std::find(v.begin(), v.end(), t) != v.end(); }

}  // namespace

// Forward reading after Seek(Prev) must continue with the next file, not with an older file of the
// list the Prev search built (it used to jump back to the oldest file found for the seek).
TEST(ArchiveModule, SeekPrevThenGetNextDataContinuesToNextFile) {
  ArchiveFixture fx("seekprev_next");
  for (const char* t : {"2026-11-26 09:50:00", "2026-11-26 10:00:00", "2026-11-26 10:10:00"})
    fx.AddFile("A", {{Utc(t), 10}, {Utc(t) + 1000, 10}, {Utc(t) + 2000, 10}});
  Api api(fx.Config());
  ASSERT_TRUE(api.Seek(Utc("2026-11-26 10:00:02.500"), false));
  const auto v = api.ReadForward(40);
  EXPECT_TRUE(StrictlyIncreasing(v));
  EXPECT_TRUE(Contains(v, Utc("2026-11-26 10:10:00"))) << "never reached the next file";
}

// GetPrevData must walk back into the previous file. (A 32-bit file start time made the reader look
// for the previous file around 1970.)
TEST(ArchiveModule, GetPrevDataCrossesIntoPreviousFile) {
  ArchiveFixture fx("prev_cross");
  for (const char* t : {"2026-11-26 10:00:00", "2026-11-26 10:10:00"})
    fx.AddFile("A", {{Utc(t), 10}, {Utc(t) + 1000, 10}, {Utc(t) + 2000, 10}});
  for (bool seek_next : {false, true}) {
    SCOPED_TRACE(seek_next ? "after Seek(Next)" : "after Seek(Prev)");
    Api api(fx.Config());
    ASSERT_TRUE(api.Seek(Utc("2026-11-26 10:10:00"), seek_next));
    const auto gop = VideoTimes(api.Gop(false));
    ASSERT_FALSE(gop.empty());
    EXPECT_EQ(gop.front(), Utc("2026-11-26 10:10:00"));
    uint64_t lowest = gop.front();
    for (const char* expect : {"2026-11-26 10:00:02", "2026-11-26 10:00:01", "2026-11-26 10:00:00"}) {
      auto prev = api.Prev();
      ASSERT_TRUE(prev.has_value()) << "GetPrevData returned null before " << Fmt(lowest);
      const auto v = VideoTimes(*prev);
      ASSERT_FALSE(v.empty());
      EXPECT_EQ(v.front(), Utc(expect));
      EXPECT_LT(v.back(), lowest);
      lowest = v.front();
    }
  }
}

// A file holding a single frame (recording stopped right after an I-frame), then a gap: forward
// reading must not return that frame again and again, and must reach the next recording.
TEST(ArchiveModule, GetNextDataPassesOneFrameFileAndGap) {
  ArchiveFixture fx("oneframe");
  fx.AddFile("A", {{Utc("2026-11-26 01:30:00"), 10}, {Utc("2026-11-26 01:30:01"), 10}});
  fx.AddFile("A", {{Utc("2026-11-26 01:40:01.166"), 1}});
  fx.AddFile("A", {{Utc("2026-11-26 04:30:58.828"), 10}, {Utc("2026-11-26 04:30:59.828"), 10}});
  Api api(fx.Config());
  ASSERT_TRUE(api.Seek(Utc("2026-11-26 03:00:00"), false));  // inside the gap: the one-frame file
  const auto v = api.ReadForward(30);
  ASSERT_FALSE(v.empty());
  EXPECT_EQ(v.front(), Utc("2026-11-26 01:40:01.166"));
  EXPECT_TRUE(StrictlyIncreasing(v));
  EXPECT_TRUE(Contains(v, Utc("2026-11-26 04:30:58.828"))) << "never reached the recording after the gap";
}

// Seek(Next) to a time inside a recording gap lands on the first frame after the gap, also when
// the time is in the same hour as the last file before the gap.
TEST(ArchiveModule, SeekNextInsideGapLandsOnNextRecording) {
  ArchiveFixture fx("seeknext_gap");
  fx.AddFile("A", {{Utc("2026-11-26 01:30:00"), 10}});
  fx.AddFile("A", {{Utc("2026-11-26 01:40:01.166"), 1}});
  fx.AddFile("A", {{Utc("2026-11-26 04:30:58.828"), 10}});
  for (const char* t : {"2026-11-26 01:40:01.200", "2026-11-26 01:50:00", "2026-11-26 02:30:00", "2026-11-26 04:00:00"}) {
    SCOPED_TRACE(t);
    Api api(fx.Config());
    ASSERT_TRUE(api.Seek(Utc(t), true));
    auto first = api.Next();
    ASSERT_TRUE(first.has_value());
    const auto v = VideoTimes(*first);
    ASSERT_FALSE(v.empty());
    EXPECT_EQ(v.front(), Utc("2026-11-26 04:30:58.828"));
  }
}

// Seek(Next) inside a GOP: the next GetNextData returns the first frame at or after the time
// (not the frame before it, and without skipping it).
TEST(ArchiveModule, SeekNextInsideGopStartsAtFirstFrameAtOrAfter) {
  ArchiveFixture fx("seeknext_gop");
  fx.AddFile("A", {{Utc("2026-11-26 10:00:00"), 10}, {Utc("2026-11-26 10:00:01"), 10}});
  struct Case {
    const char* seek;
    const char* expect;
  };
  for (const Case c : {Case{"2026-11-26 10:00:00.300", "2026-11-26 10:00:00.300"}, Case{"2026-11-26 10:00:00.350", "2026-11-26 10:00:00.400"},
                       Case{"2026-11-26 10:00:00.999", "2026-11-26 10:00:01.000"}}) {
    SCOPED_TRACE(c.seek);
    Api api(fx.Config());
    ASSERT_TRUE(api.Seek(Utc(c.seek), true));
    auto first = api.Next();
    ASSERT_TRUE(first.has_value());
    const auto v = VideoTimes(*first);
    ASSERT_FALSE(v.empty());
    EXPECT_EQ(v.front(), Utc(c.expect)) << "got " << Fmt(v.front());
  }
}

// GetPrevData after Seek(Next) must go back from the seek position (it used to take the next file
// of the Next list as the "previous" one).
TEST(ArchiveModule, GetPrevDataAfterSeekNextGoesBack) {
  ArchiveFixture fx("seeknext_prev");
  for (const char* t : {"2026-11-26 10:00:00", "2026-11-26 10:10:00", "2026-11-26 10:20:00"})
    fx.AddFile("A", {{Utc(t), 10}, {Utc(t) + 1000, 10}, {Utc(t) + 2000, 10}});
  Api api(fx.Config());
  ASSERT_TRUE(api.Seek(Utc("2026-11-26 10:10:01"), true));
  const auto gop = VideoTimes(api.Gop(false));
  ASSERT_FALSE(gop.empty());
  uint64_t lowest = gop.front();
  for (const char* expect : {"2026-11-26 10:10:00", "2026-11-26 10:00:02"}) {
    auto prev = api.Prev();
    ASSERT_TRUE(prev.has_value()) << "GetPrevData returned null before " << Fmt(lowest);
    const auto v = VideoTimes(*prev);
    ASSERT_FALSE(v.empty());
    EXPECT_EQ(v.front(), Utc(expect)) << "got " << Fmt(v.front());
    EXPECT_LT(v.back(), lowest);
    lowest = v.front();
  }
}

// Live recording: when the file being read grows, GetNextData continues with the new data and
// does not deliver the last frame it already returned once more.
TEST(ArchiveModule, GetNextDataAtLiveEdgeDoesNotRepeatLastFrame) {
  ArchiveFixture fx("live_edge");
  const uint64_t t0 = Utc("2026-11-26 10:00:00");
  fx.AddFile("A", {{t0, 10}});
  Api api(fx.Config());
  ASSERT_TRUE(api.Seek(t0, false));
  const auto first = api.ReadForward(20);
  ASSERT_EQ(first.size(), 10u);
  fx.AddFile("A", {{t0, 10}, {t0 + 1000, 10}});  // the same file, one GOP longer
  const auto more = api.ReadForward(20);
  ASSERT_FALSE(more.empty());
  EXPECT_EQ(more.front(), t0 + 1000) << "got " << Fmt(more.front()) << " after " << Fmt(first.back());
  EXPECT_TRUE(StrictlyIncreasing(more));
}

// After DeleteDevice the reader must not read from that drive any more.
TEST(ArchiveModule, DeleteDeviceStopsReadingThatDrive) {
  ArchiveFixture fx("deletedevice");
  fx.AddFile("A", {{Utc("2026-11-26 10:00:00"), 10}});
  fx.AddFile("B", {{Utc("2026-11-26 09:00:00"), 10}});
  {
    Api api(fx.Config({"A", "B"}));
    ASSERT_TRUE(api.Seek(Utc("2026-11-26 10:00:05"), false));
    auto first = api.Next();
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(VideoTimes(*first).front(), Utc("2026-11-26 10:00:00.900"));
  }
  {
    Api api(fx.Config({"B"}));  // drive A removed (DeleteDevice)
    ASSERT_TRUE(api.Seek(Utc("2026-11-26 10:00:05"), false));
    auto first = api.Next();
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(VideoTimes(*first).front(), Utc("2026-11-26 09:00:00.900")) << "still read the deleted drive";
  }
}

// DeleteDevice of the drive a stream records on: later calls for that stream used to re-create the
// drive as a null worker (archive_workers[device_session_index[id]]) and crash on it; the drive
// could not be added again either ("already disk").
TEST(ArchiveModule, DeleteDeviceOfRecordingDriveLeavesNoNullWorker) {
  ArchiveFixture fx("deletedevice_session");
  ArchiveManager* am = tester::AcquireArchiveManagerFor(fx.Config());  // save path + drive A
  const std::string drive = fx.DrivePath("A");
  SessionID session(fx.Channel(), PnxMediaArchiveInfo::EPurpose::kRecord, MediaProfile(MediaProfile::kPrimary));
  ASSERT_TRUE(am->AddSession(drive, session));
  ASSERT_TRUE(am->DeleteDevice(drive));
  EXPECT_FALSE(am->Flush(session)) << "the stream went away with its drive";
  EXPECT_FALSE(am->SetDataEncryption(session, kEncryptionNone));
  am->GetSaveStatus();     // iterates every worker: crashed on the null one
  am->GetOpenFileCount();  // same
  EXPECT_TRUE(am->AddDevice(drive)) << "the deleted drive was left behind as a null worker";
  am->DeleteDevice(drive);
}

// GetRecordTime must cover the end hour even when begin is not on the hour.
TEST(ArchiveModule, RecordTimeIncludesHourOfEndTime) {
  ArchiveFixture fx("recordtime_hours");
  fx.AddFile("A", {{Utc("2026-11-26 10:00:00"), 10}});
  fx.AddFile("A", {{Utc("2026-11-26 11:05:00"), 10}});
  Api api(fx.Config());
  PnxMediaTime b, e;
  b.FromMilliSeconds(Utc("2026-11-26 10:30:00"));
  e.FromMilliSeconds(Utc("2026-11-26 11:10:00"));
  auto ranges = api.Am()->GetRecordTime(fx.Channel(), b, e);
  uint64_t latest_end = 0;
  for (const auto& r : ranges[MediaProfile::kPrimary])
    latest_end = std::max<uint64_t>(latest_end, r->end_time);
  EXPECT_EQ(latest_end, Utc("2026-11-26 11:05:00.900")) << "latest range end " << Fmt(latest_end);
}

// GetRecordTime per profile: a tertiary recording is not reported as secondary.
TEST(ArchiveModule, RecordTimeKeepsProfilesApart) {
  ArchiveFixture fx("recordtime_profiles");
  fx.AddFile("A", {{Utc("2026-11-26 10:00:00"), 10}}, "secondary");
  fx.AddFile("A", {{Utc("2026-11-26 10:20:00"), 10}}, "tertiary");
  Api api(fx.Config());
  PnxMediaTime b, e;
  b.FromMilliSeconds(Utc("2026-11-26 10:00:00"));
  e.FromMilliSeconds(Utc("2026-11-26 10:30:00"));
  auto ranges = api.Am()->GetRecordTime(fx.Channel(), b, e);
  for (const auto& r : ranges[MediaProfile::kSecondary])
    EXPECT_LT(r->end_time, Utc("2026-11-26 10:20:00")) << "secondary range " << Fmt(r->begin_time) << " ~ " << Fmt(r->end_time);
  EXPECT_FALSE(ranges[MediaProfile::kTertiary].empty());
}

// A chunk that ends exactly at the end of the file is readable.
TEST(ArchiveModule, ChunkEndingAtEndOfFileIsReadable) {
  ArchiveFixture fx("exact_eof");
  fx.AddFile("A", {{Utc("2026-11-26 10:00:00"), 10}, {Utc("2026-11-26 10:00:01"), 10}}, "primary", true);
  Api api(fx.Config());
  ASSERT_TRUE(api.Seek(Utc("2026-11-26 10:00:01.500"), false)) << "the last chunk could not be loaded";
  const auto v = api.ReadForward(5);
  ASSERT_FALSE(v.empty());
  EXPECT_EQ(v.front(), Utc("2026-11-26 10:00:01.500"));
}

// Read contract (decided): Seek(Prev) positions at the frame at / before the time. GetNextData right
// after it starts at that frame (a P-frame here, not the I-frame). Seek(Prev) -> GetStreamGop(Target)
// -> GetNextData plays every frame once: the GOP from its I-frame up to that frame, then the rest.
TEST(ArchiveModule, SeekPrevGopTargetThenGetNextDataPlaysEachFrameOnce) {
  ArchiveFixture fx("seekprev_contract");
  const std::vector<Gop> gops = {{Utc("2026-11-26 10:00:00"), 10}, {Utc("2026-11-26 10:00:01"), 10}};
  fx.AddFile("A", gops);
  const uint64_t t = Utc("2026-11-26 10:00:00.350");
  {
    Api api(fx.Config());
    ASSERT_TRUE(api.Seek(t, false));
    auto first = api.Next();
    ASSERT_TRUE(first.has_value());
    const auto v = VideoTimes(*first);
    ASSERT_FALSE(v.empty());
    EXPECT_EQ(v.front(), Utc("2026-11-26 10:00:00.300")) << "got " << Fmt(v.front());
  }
  Api api(fx.Config());
  ASSERT_TRUE(api.Seek(t, false));
  const auto gop = api.Gop(true);
  ASSERT_FALSE(gop.empty());
  EXPECT_TRUE(gop.front().type == kArchiveTypeFrameVideo && gop.front().key) << "GetStreamGop(Target) does not start with the I-frame";
  std::vector<uint64_t> played = VideoTimes(gop);
  EXPECT_EQ(played.back(), Utc("2026-11-26 10:00:00.300"));
  for (uint64_t ts : api.ReadForward(30))
    played.push_back(ts);
  EXPECT_EQ(played, testfx::FrameTimes(gops));
}

// GetStreamGop(Target) + GetNextData: the data that follows the target frame (its metadata) is
// delivered, not skipped.
TEST(ArchiveModule, GopTargetKeepsDataOfTargetFrame) {
  ArchiveFixture fx("gop_target");
  fx.AddFile("A", {{Utc("2026-11-26 10:00:00"), 10}});
  Api api(fx.Config());
  const uint64_t target = Utc("2026-11-26 10:00:00.300");
  ASSERT_TRUE(api.Seek(target, false));
  std::vector<Item> all = api.Gop(true);
  EXPECT_EQ(VideoTimes(all).back(), target);
  if (auto next = api.Next())
    all.insert(all.end(), next->begin(), next->end());
  bool meta_of_target = false;
  for (const auto& it : all)
    meta_of_target |= it.type == kArchiveTypeMeta && it.ts == target + 5;
  EXPECT_TRUE(meta_of_target) << "the metadata of the target frame was skipped";
}
