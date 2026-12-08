// archive_manager tests on synthetic recordings. They run everywhere (no archive data needed) and pin
// down module behaviour:
//   - read path: recordings written by tests/archive_fixture.h, read with the ArchiveManager API;
//   - write path: recorded with IOWorker / ArchiveManager::PushDataGroup into a temp folder, read back.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <iterator>
#include <optional>
#include <thread>

#include "archive_fixture.h"
#include "archive_manager.h"
#include "io_worker.h"
#include "test_helpers.h"
#include "tester/archive_reader_session.h"
#include "tester/time_util.h"

using testfx::ArchiveFixture;
using testfx::Gop;
using testfx::Utc;

namespace {

namespace fs = std::filesystem;

struct Item {
  int type = 0;  // ArchiveType: kArchiveTypeFrameVideo / kArchiveTypeAudio / kArchiveTypeMeta
  uint64_t ts = 0;
  bool key = false;
  size_t size = 0;    // payload bytes
  uint64_t head = 0;  // first 8 payload bytes: the frame's own timestamp in fixture and recorded frames
};

void SetPayload(Item& it, const Pnx::Media::MediaSourceFramePtr& data) {
  if (!data)
    return;
  it.size = data->dataSize();
  if (it.size >= sizeof(it.head))
    std::memcpy(&it.head, data->data(), sizeof(it.head));
}

std::vector<Item> ChunkItems(const std::shared_ptr<ArchiveChunkBuffer>& chunk) {
  std::vector<Item> out;
  if (!chunk)
    return out;
  for (auto b = chunk->PopQueue(); b != nullptr; b = chunk->PopQueue()) {
    Item it{b->archive_type, b->timestamp_msec, false};
    if (auto v = std::dynamic_pointer_cast<VideoData>(b))
      it.key = v->archive_header.frameType == Pnx::Media::VideoFrameType::I_FRAME;
    SetPayload(it, b->buffer);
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
      SetPayload(it, d->data);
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

void AddUnreadableFile(ArchiveFixture& fx, const std::string& drive, uint64_t start_ms, bool zero_bytes) {
  const fs::path p = fx.AddFile(drive, {{start_ms, 1}});
  std::vector<char> bytes(zero_bytes ? 0 : static_cast<size_t>(g_dio_indexer_size_) * 2, 0);
  if (!zero_bytes) {
    std::memcpy(bytes.data(), "PFFT", 4);
    const uint16_t version = 1;
    std::memcpy(bytes.data() + 4, &version, sizeof(version));
  }
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

// ---- write path ----

// One video frame as the server hands it to PushDataGroup: `size` bytes (at least 8) starting with the
// frame's timestamp, so the frame read back can be checked.
std::shared_ptr<PnxMediaData> MakeVideo(const std::string& channel, uint64_t ts, bool key, size_t size) {
  std::vector<unsigned char> payload(std::max<size_t>(size, sizeof(ts)), 0);
  std::memcpy(payload.data(), &ts, sizeof(ts));
  auto frame = std::make_shared<Pnx::Media::VideoSourceFrame>(payload.data(), payload.size());
  frame->frameType = key ? Pnx::Media::VideoFrameType::I_FRAME : Pnx::Media::VideoFrameType::P_FRAME;
  frame->codecType = Pnx::Media::VideoCodecType::H264;
  frame->resolution.width = 1920;
  frame->resolution.height = 1080;
  frame->frameRate = 10.0f;
  auto d = std::make_shared<PnxMediaData>();
  d->type = Pnx::Media::MediaType::Video;
  d->channel_uuid = channel;
  d->profile = MediaProfile(MediaProfile::kPrimary);
  d->time_info.FromMilliSeconds(ts);
  d->data = frame;
  return d;
}

// The data group the server pushes for one GOP; every frame is `frame_size` bytes.
std::shared_ptr<PnxMediaArchiveDataGroup> MakeGroup(const std::string& channel, const std::string& drive, const Gop& g, size_t frame_size) {
  auto group = std::make_shared<PnxMediaArchiveDataGroup>();
  group->SetArchivingDrive(drive);
  group->purpose_ = PnxMediaArchiveInfo::EPurpose::kRecord;
  for (int i = 0; i < g.frames; ++i)
    group->PushBack(MakeVideo(channel, g.start_ms + static_cast<uint64_t>(i) * g.interval_ms, i == 0, frame_size));
  return group;
}

// The chunk ArchiveManager::PushDataGroup builds from that group (one index entry).
std::shared_ptr<ArchiveChunkBuffer> MakeChunk(const std::string& channel, const Gop& g, size_t frame_size) {
  auto chunk = std::make_shared<ArchiveChunkBuffer>();
  for (int i = 0; i < g.frames; ++i) {
    auto d = MakeVideo(channel, g.start_ms + static_cast<uint64_t>(i) * g.interval_ms, i == 0, frame_size);
    chunk->PushQueue(std::make_shared<VideoData>(d.get()));
  }
  return chunk;
}

// Records through IOWorker on the calling thread: Process() does what the drive's ArchiveWorker thread
// does, so a test decides when the write path runs and which time it sees. Collects the write results.
class DirectWriter {
 public:
  DirectWriter(const ArchiveFixture& fx, const std::string& drive)
      : fx_(fx), drive_(drive), session_(fx.Channel(), PnxMediaArchiveInfo::EPurpose::kRecord, MediaProfile(MediaProfile::kPrimary)),
        worker_(std::make_unique<IOWorker>(session_)) {
    worker_->SetPath("arch");  // the fixture's base directory
    worker_->SetStreamID(GetStreamID(session_));
    worker_->callback_write_status_iwtaw_ = [this](SessionID, bool ok, std::shared_ptr<std::vector<FrameWriteIndexData>> infos) {
      if (infos)
        for (const auto& i : *infos)
          reports_.push_back({i.packet_timestamp_msec, ok});
    };
  }
  ~DirectWriter() { Close(); }
  DirectWriter(const DirectWriter&) = delete;
  DirectWriter& operator=(const DirectWriter&) = delete;

  // Queues one GOP (one chunk, one index entry), as PushDataGroup does. `drive` overrides the drive.
  void Queue(const Gop& g, size_t frame_size = 16, const std::string& drive = "") {
    worker_->PushVideoChunkBuffer(fx_.DrivePath(drive.empty() ? drive_ : drive), MakeChunk(fx_.Channel(), g, frame_size));
  }
  // Runs the write path once, as if `seconds_later` seconds had passed.
  void Process(unsigned int seconds_later = 0) { worker_->ProcessBuffer(Now() + seconds_later); }
  void Push(const Gop& g, size_t frame_size = 16, const std::string& drive = "") {
    Queue(g, frame_size, drive);
    Process();
  }
  IOWorker& Worker() { return *worker_; }
  // Releases the IOWorker: it writes what is still buffered and closes the file (as after DeleteStream).
  void Close() { worker_.reset(); }

  bool ReportedWritten(uint64_t ts) const {
    return std::any_of(reports_.begin(), reports_.end(), [&](const Report& r) { return r.ts == ts && r.written; });
  }
  bool ReportedFailed(uint64_t ts) const {
    return std::any_of(reports_.begin(), reports_.end(), [&](const Report& r) { return r.ts == ts && !r.written; });
  }

 private:
  struct Report {
    uint64_t ts;
    bool written;
  };
  static unsigned int Now() { return static_cast<unsigned int>(time(nullptr) % UINT_MAX); }
  const ArchiveFixture& fx_;
  std::string drive_;
  SessionID session_;
  std::unique_ptr<IOWorker> worker_;
  std::vector<Report> reports_;
};

// The recorded video frames of the fixture channel from `from` on (at most `max_frames`), in GetNextData order.
std::vector<Item> ReadVideo(const ArchiveFixture& fx, uint64_t from, const std::vector<std::string>& drives = {"A"},
                            size_t max_frames = SIZE_MAX) {
  Api api(fx.Config(drives));
  std::vector<Item> out;
  if (!api.Seek(from, true))
    return out;
  for (int calls = 0; calls < 100000 && out.size() < max_frames; ++calls) {
    auto items = api.Next();
    if (!items)
      break;
    for (const auto& it : *items)
      if (it.type == kArchiveTypeFrameVideo && out.size() < max_frames)
        out.push_back(it);
  }
  return out;
}

// Frames read back are the recorded ones: each payload starts with the frame's own timestamp and has
// the recorded size, and time goes forward.
::testing::AssertionResult Intact(const std::vector<Item>& v, const std::function<size_t(uint64_t)>& size_of) {
  for (size_t i = 0; i < v.size(); ++i) {
    if (v[i].head != v[i].ts)
      return ::testing::AssertionFailure() << "frame " << i << " (" << Fmt(v[i].ts) << ") holds the data of " << v[i].head;
    if (v[i].size != size_of(v[i].ts))
      return ::testing::AssertionFailure() << "frame " << i << " (" << Fmt(v[i].ts) << "): " << v[i].size << " bytes, recorded "
                                           << size_of(v[i].ts);
    if (i > 0 && v[i].ts <= v[i - 1].ts)
      return ::testing::AssertionFailure() << "frame " << i << ": " << Fmt(v[i].ts) << " after " << Fmt(v[i - 1].ts);
  }
  return ::testing::AssertionSuccess();
}

std::vector<fs::path> DatFiles(const ArchiveFixture& fx, const std::string& drive) {
  std::vector<fs::path> out;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(fx.DrivePath(drive), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
    if (it->path().extension() == ".dat")
      out.push_back(it->path());
  std::sort(out.begin(), out.end());
  return out;
}

uint64_t FileSize(const fs::path& p) {
  std::error_code ec;
  const auto size = fs::file_size(p, ec);
  return ec ? 0 : size;
}

// While it lives, writes to `file` from offset `from` on fail (ERROR_LOCK_VIOLATION), as on a failing
// disk. The index block below `from` stays writable. Uses a byte-range lock on a second handle.
class WriteBlocker {
 public:
  WriteBlocker(const fs::path& file, uint64_t from) {
    handle_ = CreateFileW(file.wstring().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle_ == INVALID_HANDLE_VALUE) {
      ADD_FAILURE() << "cannot open " << file.string() << ": " << GetLastError();
      return;
    }
    overlapped_.Offset = static_cast<DWORD>(from);
    overlapped_.OffsetHigh = static_cast<DWORD>(from >> 32);
    if (!LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 0, kLengthHigh, &overlapped_))
      ADD_FAILURE() << "LockFileEx: " << GetLastError();
  }
  ~WriteBlocker() {
    if (handle_ == INVALID_HANDLE_VALUE)
      return;
    UnlockFileEx(handle_, 0, 0, kLengthHigh, &overlapped_);
    CloseHandle(handle_);
  }
  WriteBlocker(const WriteBlocker&) = delete;
  WriteBlocker& operator=(const WriteBlocker&) = delete;

 private:
  static constexpr DWORD kLengthHigh = 0x100;  // 1 TiB
  HANDLE handle_ = INVALID_HANDLE_VALUE;
  OVERLAPPED overlapped_{};
};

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

TEST(ArchiveModule, GetNextDataSkipsUnreadableFile) {
  struct Case {
    const char* name;
    bool zero_bytes;
    uint64_t next_after_ms;
  };
  for (const Case c : {Case{"header only", false, 297000}, Case{"zero bytes", true, 297000},
                       Case{"header only, next recording 3 hours later", false, 3 * 3600 * 1000}}) {
    SCOPED_TRACE(c.name);
    ArchiveFixture fx("skip_unreadable_next");
    const uint64_t a = Utc("2026-11-28 03:00:00"), broken = Utc("2026-11-28 03:09:54.498"), next = broken + c.next_after_ms;
    fx.AddFile("A", {{a, 10}, {a + 1000, 10}});
    AddUnreadableFile(fx, "A", broken, c.zero_bytes);
    fx.AddFile("A", {{next, 10}});
    Api api(fx.Config());
    ASSERT_TRUE(api.Seek(a, true));
    const auto v = api.ReadForward(100);
    ASSERT_FALSE(v.empty());
    EXPECT_TRUE(StrictlyIncreasing(v));
    EXPECT_TRUE(Contains(v, a + 1900));
    EXPECT_TRUE(Contains(v, next)) << "forward playback ended at " << Fmt(v.back());
  }
}

TEST(ArchiveModule, GetPrevDataSkipsUnreadableFile) {
  struct Case {
    const char* name;
    bool zero_bytes;
    uint64_t prev_before_ms;
  };
  for (const Case c : {Case{"header only", false, 594000}, Case{"zero bytes", true, 594000},
                       Case{"header only, previous recording 3 hours earlier", false, 3 * 3600 * 1000}}) {
    SCOPED_TRACE(c.name);
    ArchiveFixture fx("skip_unreadable_prev");
    const uint64_t broken = Utc("2026-11-28 03:09:54.498"), a = broken - c.prev_before_ms, next = Utc("2026-11-28 03:14:51.630");
    fx.AddFile("A", {{a, 10}, {a + 1000, 10}});
    AddUnreadableFile(fx, "A", broken, c.zero_bytes);
    fx.AddFile("A", {{next, 10}, {next + 1000, 10}});
    Api api(fx.Config());
    ASSERT_TRUE(api.Seek(next, true));
    uint64_t lowest = next;
    for (int i = 0; i < 10 && lowest > a + 1000; ++i) {
      auto prev = api.Prev();
      if (!prev.has_value() || VideoTimes(*prev).empty()) {
        ADD_FAILURE() << "reverse playback ended at " << Fmt(lowest);
        break;
      }
      const auto t = VideoTimes(*prev);
      EXPECT_LT(t.back(), lowest);
      lowest = t.front();
    }
    EXPECT_EQ(lowest, a + 1000) << "did not reach the last GOP before the unreadable file, got " << Fmt(lowest);
  }
}

// ======================================================================================================
// Write path: recorded by the module (IOWorker / PushDataGroup), read back with the read API.
// ======================================================================================================

// A stream that stops without a flush: after SAVED_TIME seconds without data the file is closed. What
// was still in the write buffer (the last seconds before the stop) must be written, not dropped.
TEST(ArchiveModule, IdleCloseWritesBufferedData) {
  ArchiveFixture fx("idle_close");
  const Gop gop{Utc("2026-11-26 10:00:00"), 10};
  {
    DirectWriter w(fx, "A");
    w.Push(gop);                // much smaller than a write block: it waits in the write buffer
    w.Process(SAVED_TIME + 1);  // no data for SAVED_TIME seconds: the file is closed
    EXPECT_FALSE(w.Worker().IsFileOpen());
  }
  EXPECT_EQ(VideoTimes(ReadVideo(fx, gop.start_ms)), testfx::FrameTimes({gop})) << "the buffered GOP was dropped at the idle close";
}

// A stream moving to a drive whose path is a prefix of the current one (/mnt/disk10 -> /mnt/disk1)
// moves there. The drive change was detected by a substring search, so it kept writing to disk10.
TEST(ArchiveModule, StreamMovesToDriveWhosePathIsAPrefix) {
  ArchiveFixture fx("drive_prefix");
  const Gop first{Utc("2026-11-26 10:00:00"), 10}, second{Utc("2026-11-26 10:00:01"), 10};
  {
    DirectWriter w(fx, "10");
    w.Push(first);
    w.Push(second, 16, "1");  // the next GOP is for drive "1"
  }
  EXPECT_EQ(VideoTimes(ReadVideo(fx, first.start_ms, {"1"})), testfx::FrameTimes({second})) << "the GOP for drive 1 is not on drive 1";
  EXPECT_EQ(VideoTimes(ReadVideo(fx, first.start_ms, {"10"})), testfx::FrameTimes({first}));
}

// A frame whose part after the first write block is exactly one block long left the write buffer full
// but not written: every later write of the file failed, and the next chunk's index entry pointed at
// data that was never written.
TEST(ArchiveModule, FrameFillingTheWriteBufferExactlyIsWritten) {
  ArchiveFixture fx("exact_block");
  const size_t block = static_cast<size_t>(g_dio_page_size_) * 256;  // IOWorker write block (primary stream, not appliance)
  const Gop first{Utc("2026-11-26 10:00:00"), 1}, second{Utc("2026-11-26 10:00:01"), 10};
  const size_t headers = MakeChunk(fx.Channel(), first, 16)->GetHeadersSize();
  const size_t big = 2 * block - headers;  // chunk headers + frame = 2 blocks
  {
    DirectWriter w(fx, "A");
    w.Push(first, big);
    w.Push(second);
  }
  const auto v = ReadVideo(fx, first.start_ms);
  EXPECT_TRUE(Intact(v, [&](uint64_t ts) { return ts == first.start_ms ? big : size_t{16}; }));
  EXPECT_EQ(VideoTimes(v), testfx::FrameTimes({first, second}));
}

// More chunks than the index block holds ((g_dio_indexer_size_ - 6) / 32 = 2559) within one file's
// time: the recording continues in a new file. Every chunk after that used to fail until the next file
// (up to 10 minutes later).
TEST(ArchiveModule, FullIndexContinuesInNewFile) {
  ArchiveFixture fx("index_full");
  const int capacity = (g_dio_indexer_size_ - 6) / static_cast<int>(sizeof(ArchiveIndexHeader));
  const uint64_t t0 = Utc("2026-11-26 10:00:00");
  std::vector<Gop> gops;
  for (int i = 0; i < capacity + 40; ++i)
    gops.push_back({t0 + static_cast<uint64_t>(i) * 100, 1});  // 10 one-frame chunks a second
  {
    DirectWriter w(fx, "A");
    for (const auto& g : gops)
      w.Push(g);
  }
  const auto v = VideoTimes(ReadVideo(fx, t0));
  EXPECT_EQ(v.size(), gops.size());
  EXPECT_EQ(v, testfx::FrameTimes(gops));
}

// Index offsets are 32-bit (ArchiveIndexHeader::file_offset is an int), and on Windows PlatformFile moved
// the file pointer with a 32-bit offset: past 2 GiB the index flush could not seek back, and the data that
// followed was written over the start of the file. A file must end before 2 GiB.
// Opt-in, it writes 2.1 GB: ARCHIVE_TEST_LARGE_FILE=1.
TEST(ArchiveModule, FramesPast2GiBAreReadable) {
  if (testutil::Env("ARCHIVE_TEST_LARGE_FILE") != "1")
    GTEST_SKIP() << "set ARCHIVE_TEST_LARGE_FILE=1 to run (writes 2.1 GB to the temp folder)";
  std::error_code ec;
  const auto space = fs::space(fs::temp_directory_path(), ec);
  if (ec || space.available < 3ull * 1024 * 1024 * 1024)
    GTEST_SKIP() << "needs 3 GB free in the temp folder";
  ArchiveFixture fx("large_file");
  const size_t frame = 4 * 1024 * 1024;
  const uint64_t t0 = Utc("2026-11-26 10:00:00");
  std::vector<Gop> gops;
  for (int i = 0; i < 520; ++i)  // 520 x 4 MiB = 2080 MiB within one file's time: the last frames lie past 2 GiB
    gops.push_back({t0 + static_cast<uint64_t>(i) * 100, 1});
  {
    DirectWriter w(fx, "A");
    for (const auto& g : gops)
      w.Push(g, frame);
  }
  const std::vector<Gop> first(gops.begin(), gops.begin() + 8), last(gops.end() - 8, gops.end());
  for (const std::vector<Gop>* part : {&first, &last}) {
    SCOPED_TRACE(part == &first ? "start of the recording" : "end of the recording");
    const auto v = ReadVideo(fx, part->front().start_ms, {"A"}, part->size());
    EXPECT_TRUE(Intact(v, [&](uint64_t) { return frame; }));
    EXPECT_EQ(VideoTimes(v), testfx::FrameTimes(*part));
  }
}

// DeleteDevice must not stop the drive (join its threads, close its files) while it holds the manager
// lock: every other channel waits meanwhile, and a write-result callback that calls the manager (here
// GetSaveStatus) deadlocks with it.
TEST(ArchiveModule, DeleteDeviceDoesNotStopTheDriveUnderTheManagerLock) {
  ArchiveFixture fx("deletedevice_lock");
  ArchiveManager* am = tester::AcquireArchiveManagerFor(fx.Config());
  const std::string drive = fx.DrivePath("A");
  const SessionID session(fx.Channel(), PnxMediaArchiveInfo::EPurpose::kRecord, MediaProfile(MediaProfile::kPrimary));
  struct Shared {
    std::atomic<bool> first{true};
    std::promise<void> in_callback;
  };
  auto shared = std::make_shared<Shared>();
  auto in_callback = shared->in_callback.get_future();
  am->CallbackWriteResult(session, [shared, am](SessionID, bool, std::shared_ptr<std::vector<FrameWriteIndexData>>) {
    if (!shared->first.exchange(false))
      return;
    shared->in_callback.set_value();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));  // DeleteDevice starts meanwhile
    am->GetSaveStatus();                                           // takes the manager lock
  });
  ASSERT_TRUE(am->PushDataGroup(MakeGroup(fx.Channel(), drive, {Utc("2026-11-26 10:00:00"), 10}, 16)));
  ASSERT_TRUE(am->Flush(session));  // the drive's thread writes the GOP and reports it
  ASSERT_EQ(in_callback.wait_for(std::chrono::seconds(10)), std::future_status::ready) << "no write result";

  auto done = std::make_shared<std::atomic<bool>>(false);
  std::thread del([am, drive, done] {
    am->DeleteDevice(drive);
    *done = true;
  });
  for (int i = 0; i < 1000 && !*done; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  if (!*done) {
    // The manager lock stays held: no later test could run.
    std::cerr << "[  FAILED  ] ArchiveModule.DeleteDeviceDoesNotStopTheDriveUnderTheManagerLock: DeleteDevice deadlocked (it "
                 "waits for the drive's thread while it holds the manager lock)"
              << std::endl;
    std::_Exit(3);
  }
  del.join();
  am->DeleteCallbackFunction(session);
}

// When the write queue overflows (disk too slow), the oldest chunks are dropped and reported as failed.
// A dropped flush marker used to overwrite the next chunk (lost without a report), and the drop cleared
// the results of chunks already in the write buffer (recorded, but never reported as written).
TEST(ArchiveModule, QueueOverflowLosesNoChunkSilently) {
  ArchiveFixture fx("queue_drop");
  const uint64_t t0 = Utc("2026-11-26 10:00:00");
  std::vector<Gop> gops;
  for (int i = 0; i <= IOWORKER_QUEUE_MAX_COUNT + 1; ++i)
    gops.push_back({t0 + static_cast<uint64_t>(i) * 1000, 10});
  DirectWriter w(fx, "A");
  w.Push(gops[0]);                   // in the write buffer, not reported yet
  w.Worker().Flush(kFlushTypeNone);  // a flush marker, then a full queue behind it
  for (size_t i = 1; i + 1 < gops.size(); ++i)
    w.Queue(gops[i]);
  std::this_thread::sleep_for(std::chrono::milliseconds(IOWORKER_QUEUE_DROP_AGE_MSEC + 200));  // old enough to be dropped
  w.Queue(gops.back());              // overflow: the marker and the oldest chunk are dropped
  w.Process();
  w.Close();
  const auto recorded = VideoTimes(ReadVideo(fx, t0));
  std::vector<uint64_t> lost, unreported;
  for (uint64_t ts : testfx::FrameTimes(gops)) {
    const bool on_disk = Contains(recorded, ts);
    if (!on_disk && !w.ReportedFailed(ts))
      lost.push_back(ts);
    if (on_disk && !w.ReportedWritten(ts))
      unreported.push_back(ts);
  }
  EXPECT_TRUE(lost.empty()) << lost.size() << " frames lost without a failure report, from " << Fmt(lost.front());
  EXPECT_TRUE(unreported.empty()) << unreported.size() << " recorded frames never reported as written, from " << Fmt(unreported.front());
}

// GetMemoryFrames returns the recording stream's chunk that holds the time. It ignored its profile
// argument (the stream was looked up as profile "unknown"), so it always returned null.
TEST(ArchiveModule, GetMemoryFramesReturnsTheChunkJustRecorded) {
  ArchiveFixture fx("memory_frames");
  ArchiveManager* am = tester::AcquireArchiveManagerFor(fx.Config());
  const std::string drive = fx.DrivePath("A");
  const MediaProfile primary(MediaProfile::kPrimary);
  const Gop gop{Utc("2026-11-26 10:00:00"), 10};
  ASSERT_TRUE(am->PushDataGroup(MakeGroup(fx.Channel(), drive, gop, 16)));
  std::shared_ptr<ArchiveChunkBuffer> chunk;
  for (int i = 0; i < 300 && !chunk; ++i) {  // the drive's thread takes the chunk asynchronously
    chunk = am->GetMemoryFrames(fx.Channel(), primary, static_cast<int64_t>(gop.start_ms + 500));
    if (!chunk)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_NE(chunk, nullptr) << "GetMemoryFrames found nothing";
  if (chunk) {
    EXPECT_EQ(chunk->GetChunkBeginTime(), gop.start_ms);
    EXPECT_EQ(chunk->GetChunkEndTime(), gop.start_ms + 900);
    EXPECT_NE(am->GetMemoryFrames(fx.Channel(), primary, static_cast<int64_t>(gop.start_ms)), nullptr) << "not found at its I-frame's time";
    EXPECT_NE(am->GetMemoryFrames(fx.Channel(), primary, static_cast<int64_t>(gop.start_ms + 900)), nullptr)
        << "not found at its last frame's time";
  }
  am->DeleteDevice(drive);  // stops the stream and closes its file before the fixture folder is removed
}

// Write errors in the middle of a file (a failing disk): the index keeps no entry for data that was not
// written, recording continues, and frames that were not written are not reported as written. After an
// error the in-memory index list was out of step with the index block, so the next error left an entry
// that pointed at data written later; the rest of the failed chunk was reported as written.
TEST(ArchiveModule, WriteErrorsKeepIndexInStep) {
  ArchiveFixture fx("write_errors");
  const size_t frame = 300 * 1024;  // a GOP of 5 frames is 1.5 MB: every GOP writes at least one block
  const uint64_t t0 = Utc("2026-11-26 10:00:00");
  std::vector<Gop> gops;
  for (int i = 0; i < 7; ++i)
    gops.push_back({t0 + static_cast<uint64_t>(i) * 1000, 5});
  DirectWriter w(fx, "A");
  w.Push(gops[0], frame);
  const auto files = DatFiles(fx, "A");
  ASSERT_EQ(files.size(), 1u);
  for (int i = 1; i < 7; ++i) {
    if (i == 1 || i == 4) {
      WriteBlocker error(files[0], FileSize(files[0]));  // the next block cannot be written
      w.Push(gops[i], frame);
    } else {
      w.Push(gops[i], frame);
    }
  }
  w.Close();
  const auto v = ReadVideo(fx, t0);
  EXPECT_TRUE(Intact(v, [&](uint64_t) { return frame; }));
  const auto recorded = VideoTimes(v);
  for (int i : {2, 5, 6})
    for (uint64_t ts : testfx::FrameTimes({gops[i]}))
      EXPECT_TRUE(Contains(recorded, ts)) << "GOP " << i << " (recorded between / after the errors) is missing " << Fmt(ts);
  for (int i : {1, 4})
    for (uint64_t ts : testfx::FrameTimes({gops[i]}))
      EXPECT_FALSE(w.ReportedWritten(ts)) << "GOP " << i << " was not written, but " << Fmt(ts) << " was reported as written";
}

// A frame larger than two write blocks is written block by block (FireBuffer), which ignored write
// errors: the frame stayed indexed, its entry never counted as written, and no later chunk of the file
// was indexed.
TEST(ArchiveModule, WriteErrorInLargeFrameIsHandled) {
  ArchiveFixture fx("write_error_large");
  const size_t block = static_cast<size_t>(g_dio_page_size_) * 256;  // IOWorker write block (primary stream, not appliance)
  const uint64_t t0 = Utc("2026-11-26 10:00:00");
  const Gop opening{t0, 1}, big{t0 + 1000, 1}, after1{t0 + 2000, 10}, after2{t0 + 3000, 10};
  {
    DirectWriter w(fx, "A");
    w.Push(opening);
    const auto files = DatFiles(fx, "A");
    ASSERT_EQ(files.size(), 1u);
    {
      WriteBlocker error(files[0], FileSize(files[0]) + block);  // the large frame's first block is written, the rest fails
      w.Push(big, 3 * block);
    }
    w.Push(after1);
    w.Push(after2);
  }
  const auto v = ReadVideo(fx, t0);
  EXPECT_TRUE(Intact(v, [&](uint64_t ts) { return ts == big.start_ms ? 3 * block : size_t{16}; }));
  const auto recorded = VideoTimes(v);
  for (uint64_t ts : testfx::FrameTimes({after1, after2}))
    EXPECT_TRUE(Contains(recorded, ts)) << Fmt(ts) << " (recorded after the error) is missing";
}

// When the last write of a file fails (at close), the file is still closed. The handle leaked: the file
// stayed open, and could not be deleted, until the process exited.
TEST(ArchiveModule, FileIsClosedWhenItsLastWriteFails) {
  ArchiveFixture fx("close_error");
  DirectWriter w(fx, "A");
  w.Push({Utc("2026-11-26 10:00:00"), 10});
  const auto files = DatFiles(fx, "A");
  ASSERT_EQ(files.size(), 1u);
  {
    WriteBlocker error(files[0], FileSize(files[0]));  // the data written at close
    w.Close();
  }
  std::error_code ec;
  fs::remove(files[0], ec);
  EXPECT_FALSE(ec) << "the recorder still holds the file open: " << ec.message();
}

// A new file never overwrites an existing one. With the file name of its start time taken, the recorder
// tried the start time + 1 ms, and opened that file even when it existed too (OPEN_ALWAYS).
TEST(ArchiveModule, NewFileDoesNotOverwriteExistingRecording) {
  ArchiveFixture fx("no_overwrite");
  const uint64_t t0 = Utc("2026-11-26 10:00:00");
  const fs::path a = fx.AddFile("A", {{t0, 10}});
  const fs::path b = fx.AddFile("A", {{t0 + 1, 10}});  // the name the recorder tries next
  auto bytes = [](const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  const std::string a_before = bytes(a), b_before = bytes(b);
  {
    DirectWriter w(fx, "A");
    w.Push({t0, 5});  // a recording that starts at t0 as well
  }
  EXPECT_TRUE(bytes(a) == a_before) << a.filename().string() << " was changed";
  EXPECT_TRUE(bytes(b) == b_before) << b.filename().string() << " was overwritten";
  EXPECT_EQ(DatFiles(fx, "A").size(), 3u) << "the new recording needs a file of its own";
}
