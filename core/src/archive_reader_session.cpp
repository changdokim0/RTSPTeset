#include "tester/archive_reader_session.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <typeinfo>

#include "archive_manager.h"
#include "blaze_logger.h"
#include "file_searcher.h"
#include "reader_object.h"
#include "tester/time_util.h"

namespace tester {

namespace {

class Stopwatch {
 public:
  double ElapsedMs() const { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0_).count(); }

 private:
  std::chrono::steady_clock::time_point t0_ = std::chrono::steady_clock::now();
};

ArchiveType ToArchiveType(ReadDataType t) {
  switch (t) {
    case ReadDataType::Video: return kArchiveTypeFrameVideo;
    case ReadDataType::Audio: return kArchiveTypeAudio;
    case ReadDataType::Meta: return kArchiveTypeMeta;
    default: return kArchiveTypeNone;
  }
}

std::filesystem::path ToPath(const std::string& utf8) { return std::filesystem::path(Utf8ToWide(utf8)); }

PnxMediaTime ToPnxTime(uint64_t ms) {
  PnxMediaTime t;
  t.FromMilliSeconds(ms);
  return t;
}

// ---- ArchiveManager singleton state (save path / drives currently applied) ----
std::mutex g_am_mtx;
bool g_am_used = false;
bool g_am_destroyed = false;
std::string g_am_save_path;
std::set<std::string> g_am_drives;

ArchiveManager* AcquireArchiveManager(const ReaderConfig& cfg) {
  std::lock_guard<std::mutex> lock(g_am_mtx);
  ArchiveManager* am = ArchiveManager::getInstance();
  if (g_am_destroyed) {
    am->Restart();
    g_am_destroyed = false;
    g_am_drives.clear();  // Destroy() dropped the workers
  }
  const bool first_use = !g_am_used;
  g_am_used = true;
  if (first_use || cfg.base_directory != g_am_save_path) {
    am->SetSavePath(ToPath(cfg.base_directory));
    g_am_save_path = cfg.base_directory;
  }
  const std::set<std::string> wanted(cfg.drives.begin(), cfg.drives.end());
  for (const auto& d : g_am_drives) {
    if (!wanted.count(d)) {
      // Note: ArchiveManager::DeleteDevice does not remove the drive from its internal ReaderWorker,
      // so reads may still search a removed drive until the tester restarts.
      am->DeleteDevice(Utf8ToAcp(d));
    }
  }
  for (const auto& d : wanted) {
    if (!g_am_drives.count(d) && !am->HasDevice(Utf8ToAcp(d)))
      am->AddDevice(Utf8ToAcp(d));
  }
  g_am_drives = wanted;
  return am;
}

// PnxMediaDataGroup (ArchiveManager::GetNextData) -> FrameRecords. The archive_object.h
// constructors rebuild the StreamBuffer view (header fields + payload) from each PnxMediaData.
void AppendGroup(const std::shared_ptr<PnxMediaDataGroup>& group, size_t group_index, std::vector<FrameRecord>& out) {
  if (!group)
    return;
  while (group->GetNumber() > 0) {
    std::shared_ptr<PnxMediaData> d = group->PopFront();
    if (!d || !d->data)
      continue;
    std::shared_ptr<StreamBuffer> sb;
    switch (d->type) {
      case Pnx::Media::MediaType::Video: sb = std::make_shared<VideoData>(d.get()); break;
      case Pnx::Media::MediaType::Audio: sb = std::make_shared<AudioData>(d.get()); break;
      case Pnx::Media::MediaType::MetaData: sb = std::make_shared<MetaData>(d.get()); break;
      default: continue;
    }
    out.push_back(MakeRecord(sb, out.size(), group_index));
  }
}

void AppendChunk(const std::shared_ptr<ArchiveChunkBuffer>& chunk, size_t group_index, ReadResult& r) {
  r.chunk_begin_ms = chunk->GetChunkBeginTime();
  r.chunk_end_ms = chunk->GetChunkEndTime();
  for (auto b = chunk->PopQueue(); b != nullptr; b = chunk->PopQueue())
    r.records.push_back(MakeRecord(b, r.records.size(), group_index));
}

}  // namespace

const char* ReadDataTypeName(ReadDataType t) {
  switch (t) {
    case ReadDataType::Video: return "Video";
    case ReadDataType::Audio: return "Audio";
    case ReadDataType::Meta: return "Meta";
    default: return "All";
  }
}

void ShutdownArchiveManager() {
  std::lock_guard<std::mutex> lock(g_am_mtx);
  if (!g_am_used || g_am_destroyed)
    return;
  ArchiveManager::getInstance()->Destroy();
  g_am_destroyed = true;
}

ArchiveReaderSession::ArchiveReaderSession(ReaderConfig config) : config_(std::move(config)) {}

ArchiveReaderSession::~ArchiveReaderSession() = default;

void ArchiveReaderSession::FillPosition(ReadResult& r) const {
  if (!reader_)
    return;
  r.position_ms = reader_->GetCurrentPositionTime();
  r.current_file = reader_->FileName();
}

ReadResult ArchiveReaderSession::SeekImpl(uint64_t time_ms, bool next) {
  Stopwatch sw;
  ReadResult r;
  r.operation = std::string("Seek ") + (next ? "Next " : "Prev ") + std::to_string(time_ms);
  ArchiveManager* am = AcquireArchiveManager(config_);
  reader_ = std::make_shared<ReaderObject>(MediaProfile(config_.profile));
  group_counter_ = 0;
  r.ok = am->Seek(config_.channel_id, ToPnxTime(time_ms), next ? kArchiveReadNext : kArchiveReadPrev, reader_);
  r.message = r.ok ? "Seek ok" : "Seek failed";
  r.elapsed_ms = sw.ElapsedMs();
  FillPosition(r);
  if (r.ok)
    r.hint = "Seek only positions the reader. Fetch frames with GetNextData / GetStreamGop (or use Seek+Read), then click a row to preview it.";
  else
    SuggestNearest(time_ms, r);
  BLAZE_LOG_INFO("[Tester] {} -> {} ({:.1f} ms)", r.operation, r.ok, r.elapsed_ms);
  return r;
}

// Explains a failed Seek and proposes the nearest recordings (FileSearcher, read-only and cheap).
void ArchiveReaderSession::SuggestNearest(uint64_t time_ms, ReadResult& r) const {
  // Start time of the nearest recording file before / after `time_ms` for `profile` (0 = none).
  auto nearest = [&](int profile, bool after) -> uint64_t {
    uint64_t best = 0;
    for (const auto& drive : config_.drives) {
      try {
        auto files = FileSearcher::GetNearestFileNames(ToPath(drive), ToPath(config_.base_directory), config_.channel_id, time_ms,
                                                       MediaProfile(profile), after ? kArchiveReadNext : kArchiveReadPrev, true);
        if (!files)
          continue;
        for (const auto& f : *files) {
          if (f.time_stamp_ == 0)
            continue;
          if (after ? (f.time_stamp_ > time_ms && (best == 0 || f.time_stamp_ < best))
                    : (f.time_stamp_ <= time_ms && f.time_stamp_ > best))
            best = f.time_stamp_;
        }
      } catch (...) {  // FileSearcher may throw on missing folders; a suggestion is optional
      }
    }
    return best;
  };

  if (config_.profile == MediaProfile::kAuto) {
    // 'Auto' never matches *_primary / *_secondary files: look for recordings with a real profile.
    for (int profile : {static_cast<int>(MediaProfile::kPrimary), static_cast<int>(MediaProfile::kSecondary)}) {
      r.suggest_prev_ms = nearest(profile, false);
      r.suggest_next_ms = nearest(profile, true);
      if (r.suggest_prev_ms || r.suggest_next_ms) {
        r.suggest_profile = profile;
        break;
      }
    }
    r.hint = std::string("Profile is 'Auto': archive files are named *_primary / *_secondary, so nothing matches.") +
             (r.suggest_profile ? " The buttons below switch the profile to " + MediaProfile(r.suggest_profile).ToString() +
                                      " and read the nearest recording."
                                : " Select Primary or Secondary (no recording was found for either).");
    return;
  }

  r.suggest_prev_ms = nearest(config_.profile, false);
  r.suggest_next_ms = nearest(config_.profile, true);
  if (r.suggest_prev_ms == 0 && r.suggest_next_ms == 0)
    r.hint = "No recording file found for this channel/profile on the configured drives. Check Base directory (it must NOT end with the "
             "channel id), Drives and Channel id.";
  else
    r.hint = "No data at this time. Jump to the nearest recording below.";
}

// When the first video record of a result is a P-frame (e.g. after a Seek into the middle of a GOP),
// fetch the frames from its I-frame with a *separate* ReaderObject so the result can be decoded.
// The reader under test (reader_) is not touched. Failures are ignored: the prefix is optional.
void ArchiveReaderSession::AttachDecodePrefix(ReadResult& r) const {
  const FrameRecord* first = nullptr;
  for (const auto& rec : r.records)
    if (rec.IsVideo()) {
      first = &rec;
      break;
    }
  if (!first || first->IsKeyFrame())
    return;
  try {
    ArchiveManager* am = AcquireArchiveManager(config_);
    auto side = std::make_shared<ReaderObject>(MediaProfile(config_.profile));
    if (!am->Seek(config_.channel_id, ToPnxTime(first->timestamp_ms), kArchiveReadPrev, side))
      return;
    auto gop = am->GetStreamGop(kArchiveChunkReadFull, side);
    if (!gop)
      return;
    std::vector<FrameRecord> frames;
    for (auto b = gop->PopQueue(); b != nullptr; b = gop->PopQueue()) {
      FrameRecord rec = MakeRecord(b, frames.size(), 0);
      if (rec.IsVideo() && rec.codec == first->codec && rec.timestamp_ms < first->timestamp_ms)
        frames.push_back(std::move(rec));
    }
    // Keep only the last GOP before the first record: from its I-frame onward.
    size_t start = frames.size();
    for (size_t i = frames.size(); i-- > 0;)
      if (frames[i].IsKeyFrame()) {
        start = i;
        break;
      }
    if (start == frames.size())
      return;  // no I-frame found
    for (size_t i = start; i < frames.size(); ++i) {
      frames[i].index = r.decode_prefix.size();
      r.decode_prefix.push_back(std::move(frames[i]));
    }
  } catch (...) {
  }
}

ReadResult ArchiveReaderSession::GetNextImpl(ReadDataType type, int calls) {
  Stopwatch sw;
  ReadResult r;
  r.operation = std::string("GetNextData ") + ReadDataTypeName(type) + " x" + std::to_string(calls);
  if (!reader_) {
    r.message = "no reader - Seek or OpenFile first";
    return r;
  }
  ArchiveManager* am = AcquireArchiveManager(config_);
  int done = 0;
  for (; done < calls; ++done) {
    auto group = am->GetNextData(reader_, cseq_++, ToArchiveType(type));
    if (!group)
      break;
    AppendGroup(group, group_counter_++, r.records);
  }
  r.ok = done > 0;
  r.message = std::to_string(done) + " call(s) returned data" + (done < calls ? " (end of data)" : "");
  r.elapsed_ms = sw.ElapsedMs();
  AttachDecodePrefix(r);
  FillPosition(r);
  return r;
}

ReadResult ArchiveReaderSession::GetPrevImpl(ReadDataType type) {
  Stopwatch sw;
  ReadResult r;
  r.operation = std::string("GetPrevData ") + ReadDataTypeName(type);
  if (!reader_) {
    r.message = "no reader - Seek or OpenFile first";
    return r;
  }
  ArchiveManager* am = AcquireArchiveManager(config_);
  std::shared_ptr<BaseBuffer> buf = am->GetPrevData(reader_, ToArchiveType(type));
  const size_t group = group_counter_++;
  if (auto chunk = std::dynamic_pointer_cast<ArchiveChunkBuffer>(buf)) {
    AppendChunk(chunk, group, r);  // video: a whole GOP
    r.ok = true;
    r.message = "GOP of " + std::to_string(r.records.size()) + " packets";
  } else if (auto sb = std::dynamic_pointer_cast<StreamBuffer>(buf)) {
    r.records.push_back(MakeRecord(sb, 0, group));
    r.ok = true;
    r.message = "1 packet";
  } else {
    r.message = buf ? "returned an unknown buffer type" : "returned null (start of data)";
  }
  r.elapsed_ms = sw.ElapsedMs();
  AttachDecodePrefix(r);
  FillPosition(r);
  return r;
}

ReadResult ArchiveReaderSession::GetGopImpl(bool target_only) {
  Stopwatch sw;
  ReadResult r;
  r.operation = std::string("GetStreamGop ") + (target_only ? "Target" : "Full");
  if (!reader_) {
    r.message = "no reader - Seek or OpenFile first";
    return r;
  }
  ArchiveManager* am = AcquireArchiveManager(config_);
  auto chunk = am->GetStreamGop(target_only ? kArchiveChunkReadTarget : kArchiveChunkReadFull, reader_);
  if (chunk) {
    AppendChunk(chunk, group_counter_++, r);
    r.ok = true;
    r.message = std::to_string(r.records.size()) + " packets";
  } else {
    r.message = "returned null";
  }
  r.elapsed_ms = sw.ElapsedMs();
  AttachDecodePrefix(r);
  FillPosition(r);
  return r;
}

ReadResult ArchiveReaderSession::GetChunkImpl(bool target_only) {
  Stopwatch sw;
  ReadResult r;
  r.operation = std::string("GetStreamChunk ") + (target_only ? "Target" : "Full");
  if (!reader_) {
    r.message = "no reader - Seek or OpenFile first";
    return r;
  }
  ArchiveManager* am = AcquireArchiveManager(config_);
  auto chunk = am->GetStreamChunk(target_only ? kArchiveChunkReadTarget : kArchiveChunkReadFull, reader_);
  if (chunk) {
    AppendChunk(chunk, group_counter_++, r);
    r.ok = true;
    r.message = std::to_string(r.records.size()) + " packets";
  } else {
    r.message = "returned null";
  }
  r.elapsed_ms = sw.ElapsedMs();
  AttachDecodePrefix(r);
  FillPosition(r);
  return r;
}

ReadResult ArchiveReaderSession::SeekAndReadImpl(uint64_t time_ms, bool next, size_t max_frames) {
  Stopwatch sw;
  ReadResult r = SeekImpl(time_ms, next);
  r.operation = std::string("Seek+Read ") + (next ? "Next " : "Prev ") + std::to_string(time_ms) + " max " + std::to_string(max_frames);
  if (!r.ok) {
    r.elapsed_ms = sw.ElapsedMs();
    return r;
  }
  ArchiveManager* am = AcquireArchiveManager(config_);
  size_t video = 0;
  size_t calls = 0;
  while (video < max_frames) {
    auto group = am->GetNextData(reader_, cseq_++, kArchiveTypeNone);
    if (!group)
      break;
    ++calls;
    const size_t before = r.records.size();
    AppendGroup(group, group_counter_++, r.records);
    for (size_t i = before; i < r.records.size(); ++i)
      video += r.records[i].IsVideo() ? 1 : 0;
  }
  r.hint = r.records.empty() ? "Seek succeeded but GetNextData returned nothing (end of data)." : "Click a video row to preview the frame.";
  r.message += "; " + std::to_string(calls) + " GetNextData call(s), " + std::to_string(video) + " video frame(s)" +
               (video < max_frames ? " (end of data)" : "");
  r.elapsed_ms = sw.ElapsedMs();
  AttachDecodePrefix(r);
  FillPosition(r);
  return r;
}

ReadResult ArchiveReaderSession::RecordTimeImpl(uint64_t begin_ms, uint64_t end_ms) {
  Stopwatch sw;
  ReadResult r;
  r.operation = "GetRecordTime " + std::to_string(begin_ms) + " ~ " + std::to_string(end_ms);
  ArchiveManager* am = AcquireArchiveManager(config_);
  auto times = am->GetRecordTime(config_.channel_id, ToPnxTime(begin_ms), ToPnxTime(end_ms));
  for (const auto& [profile, list] : times) {
    for (const auto& t : list) {
      if (t)
        r.ranges.push_back({WideToUtf8(t->drive.wstring()), t->profile_type.ToString(), t->begin_time, t->end_time});
    }
  }
  r.ok = !r.ranges.empty();
  r.message = std::to_string(r.ranges.size()) + " range(s) in " + std::to_string(times.size()) + " profile(s)";
  r.elapsed_ms = sw.ElapsedMs();
  return r;
}

ReadResult ArchiveReaderSession::ArchiveSizeImpl(uint64_t begin_ms, uint64_t end_ms) {
  Stopwatch sw;
  ReadResult r;
  r.operation = "GetArchiveSize " + std::to_string(begin_ms) + " ~ " + std::to_string(end_ms) + " " + MediaProfile(config_.profile).ToString();
  ArchiveManager* am = AcquireArchiveManager(config_);
  uint64_t rec_ms = 0;
  r.size_bytes = am->GetArchiveSize(config_.channel_id, MediaProfile(config_.profile), ToPnxTime(begin_ms), ToPnxTime(end_ms), rec_ms);
  r.recording_ms = rec_ms;
  r.ok = r.size_bytes > 0;
  char buf[160];
  snprintf(buf, sizeof(buf), "%llu bytes (%.2f MB), recorded %.3f s", static_cast<unsigned long long>(r.size_bytes), r.size_bytes / (1024.0 * 1024.0),
           rec_ms / 1000.0);
  r.message = buf;
  r.elapsed_ms = sw.ElapsedMs();
  return r;
}

ReadResult ArchiveReaderSession::OpenFileImpl(const std::string& utf8_path, uint64_t time_ms) {
  Stopwatch sw;
  ReadResult r;
  r.operation = "OpenFile " + utf8_path;
  AcquireArchiveManager(config_);
  reader_ = std::make_shared<ReaderObject>(MediaProfile(config_.profile));
  group_counter_ = 0;
  if (!reader_->FileOpen(Utf8ToAcp(utf8_path))) {
    r.message = "FileOpen failed";
  } else if (!reader_->ParseMainHeader()) {
    r.message = "ParseMainHeader failed";
  } else if (!reader_->LoadDataByIndex(time_ms, kArchiveReadNext)) {
    r.message = "LoadDataByIndex failed";
  } else {
    r.ok = true;
    r.message = "opened";
  }
  if (!r.ok)
    reader_.reset();
  r.elapsed_ms = sw.ElapsedMs();
  FillPosition(r);
  return r;
}

ReadResult ArchiveReaderSession::NearestFilesImpl(uint64_t time_ms, bool next, bool include_current) {
  Stopwatch sw;
  ReadResult r;
  r.operation = std::string("FileSearcher::GetNearestFileNames ") + (next ? "Next " : "Prev ") + std::to_string(time_ms);
  for (const auto& drive : config_.drives) {
    auto files = FileSearcher::GetNearestFileNames(ToPath(drive), ToPath(config_.base_directory), config_.channel_id, time_ms,
                                                   MediaProfile(config_.profile), next ? kArchiveReadNext : kArchiveReadPrev,
                                                   include_current);
    if (!files)
      continue;
    for (const auto& f : *files)
      r.files.push_back({f.file_name_, f.file_path_, f.time_stamp_, drive, MediaProfile(config_.profile).ToString()});
  }
  r.ok = !r.files.empty();
  r.message = std::to_string(r.files.size()) + " file(s) on " + std::to_string(config_.drives.size()) + " drive(s)";
  r.elapsed_ms = sw.ElapsedMs();
  return r;
}

}  // namespace tester

// ---- Public API: every call is guarded so an exception thrown inside archive_manager becomes a
// failed result (with the exception text) instead of escaping to the caller / UI thread. ----
namespace tester {

namespace {
template <typename F>
ReadResult Guard(const std::string& operation, F&& fn) {
  std::string what;
  try {
    return fn();
  } catch (const std::exception& e) {
    what = std::string(typeid(e).name()) + ": " + e.what();
  } catch (...) {
    what = "unknown (non-std) exception";
  }
  ReadResult r;
  r.operation = operation;
  r.ok = false;
  r.exception = what;
  r.message = "EXCEPTION thrown by archive_manager - " + what;
  BLAZE_LOG_ERROR("[Tester] {} threw: {}", operation, what);
  return r;
}
std::string Ms(uint64_t v) { return std::to_string(v); }
}  // namespace

ReadResult ArchiveReaderSession::Seek(uint64_t time_ms, bool next) {
  return Guard(std::string("Seek ") + (next ? "Next " : "Prev ") + Ms(time_ms), [&] { return SeekImpl(time_ms, next); });
}
ReadResult ArchiveReaderSession::GetNext(ReadDataType type, int calls) {
  return Guard(std::string("GetNextData ") + ReadDataTypeName(type), [&] { return GetNextImpl(type, calls); });
}
ReadResult ArchiveReaderSession::GetPrev(ReadDataType type) {
  return Guard(std::string("GetPrevData ") + ReadDataTypeName(type), [&] { return GetPrevImpl(type); });
}
ReadResult ArchiveReaderSession::GetGop(bool target_only) {
  return Guard(std::string("GetStreamGop ") + (target_only ? "Target" : "Full"), [&] { return GetGopImpl(target_only); });
}
ReadResult ArchiveReaderSession::GetChunk(bool target_only) {
  return Guard(std::string("GetStreamChunk ") + (target_only ? "Target" : "Full"), [&] { return GetChunkImpl(target_only); });
}
ReadResult ArchiveReaderSession::SeekAndRead(uint64_t time_ms, bool next, size_t max_frames) {
  return Guard(std::string("Seek+Read ") + (next ? "Next " : "Prev ") + Ms(time_ms), [&] { return SeekAndReadImpl(time_ms, next, max_frames); });
}
ReadResult ArchiveReaderSession::RecordTime(uint64_t begin_ms, uint64_t end_ms) {
  return Guard("GetRecordTime " + Ms(begin_ms) + " ~ " + Ms(end_ms), [&] { return RecordTimeImpl(begin_ms, end_ms); });
}
ReadResult ArchiveReaderSession::ArchiveSize(uint64_t begin_ms, uint64_t end_ms) {
  return Guard("GetArchiveSize " + Ms(begin_ms) + " ~ " + Ms(end_ms), [&] { return ArchiveSizeImpl(begin_ms, end_ms); });
}
ReadResult ArchiveReaderSession::OpenFile(const std::string& utf8_path, uint64_t time_ms) {
  return Guard("OpenFile " + utf8_path, [&] { return OpenFileImpl(utf8_path, time_ms); });
}
ReadResult ArchiveReaderSession::NearestFiles(uint64_t time_ms, bool next, bool include_current) {
  return Guard(std::string("FileSearcher::GetNearestFileNames ") + (next ? "Next " : "Prev ") + Ms(time_ms),
               [&] { return NearestFilesImpl(time_ms, next, include_current); });
}

}  // namespace tester

namespace tester {
ArchiveManager* AcquireArchiveManagerFor(const ReaderConfig& cfg) { return AcquireArchiveManager(cfg); }
}  // namespace tester
