#include "tester/archive_reader_session.h"

#include <chrono>
#include <filesystem>
#include <map>

#include "blaze_logger.h"
#include "file_searcher.h"
#include "reader_object.h"
#include "reader_worker.h"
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

}  // namespace

const char* ReadDataTypeName(ReadDataType t) {
  switch (t) {
    case ReadDataType::Video: return "Video";
    case ReadDataType::Audio: return "Audio";
    case ReadDataType::Meta: return "Meta";
    default: return "All";
  }
}

ArchiveReaderSession::ArchiveReaderSession(ReaderConfig config) : config_(std::move(config)), worker_(std::make_unique<ReaderWorker>()) {
  worker_->SetData(ToPath(config_.base_directory));
  for (const auto& d : config_.drives)
    worker_->AddDrive(ToPath(d));
}

ArchiveReaderSession::~ArchiveReaderSession() = default;

void ArchiveReaderSession::FillPosition(ReadResult& r) const {
  if (!reader_)
    return;
  r.position_ms = reader_->GetCurrentPositionTime();
  r.current_file = reader_->FileName();
}

bool ArchiveReaderSession::SeekImpl(uint64_t time_ms, bool next, std::string& log) {
  // Mirrors the server's ArchiveL seek wrapper: for "next" seeks it first positions on the
  // previous GOP and, when the target lies inside that GOP, reads forward to it.
  PnxMediaTime time;
  time.FromMilliSeconds(time_ms);
  if (next) {
    worker_->Seek(config_.channel_id, time_ms, kArchiveReadPrev, reader_);
    log += "Seek(prev) for next; ";
    if (reader_->IsInGOP(time)) {
      reader_->ClearFileList();
      while (reader_->GetChunkEndTime() < time_ms) {
        if (worker_->GetNextData(kArchiveTypeFrameVideo, reader_) == std::nullopt) {
          log += "reached end while advancing inside GOP";
          return false;
        }
      }
      log += "target inside GOP";
      return true;
    }
  }
  bool ok = worker_->Seek(config_.channel_id, time_ms, next ? kArchiveReadNext : kArchiveReadPrev, reader_);
  log += ok ? "Seek ok" : "Seek failed";
  return ok;
}

ReadResult ArchiveReaderSession::Seek(uint64_t time_ms, bool next) {
  Stopwatch sw;
  ReadResult r;
  r.operation = std::string("Seek ") + (next ? "Next " : "Prev ") + std::to_string(time_ms);
  reader_ = std::make_shared<ReaderObject>(MediaProfile(config_.profile));
  group_counter_ = 0;
  r.ok = SeekImpl(time_ms, next, r.message);
  r.elapsed_ms = sw.ElapsedMs();
  FillPosition(r);
  BLAZE_LOG_INFO("[Tester] {} -> {} ({:.1f} ms) {}", r.operation, r.ok, r.elapsed_ms, r.message);
  return r;
}

ReadResult ArchiveReaderSession::OpenFile(const std::string& utf8_path, uint64_t time_ms) {
  Stopwatch sw;
  ReadResult r;
  r.operation = "OpenFile " + utf8_path;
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

ReadResult ArchiveReaderSession::GetNext(ReadDataType type, int calls) {
  Stopwatch sw;
  ReadResult r;
  r.operation = std::string("GetNextData ") + ReadDataTypeName(type) + " x" + std::to_string(calls);
  if (!reader_) {
    r.message = "no reader - Seek or OpenFile first";
    return r;
  }
  int done = 0;
  for (; done < calls; ++done) {
    auto data = worker_->GetNextData(ToArchiveType(type), reader_);
    if (!data)
      break;
    AppendRecords(*data, group_counter_++, r.records);
  }
  r.ok = done > 0;
  r.message = std::to_string(done) + " call(s) returned data" + (done < calls ? " (end of data)" : "");
  r.elapsed_ms = sw.ElapsedMs();
  FillPosition(r);
  return r;
}

ReadResult ArchiveReaderSession::GetGop(bool target_only) {
  Stopwatch sw;
  ReadResult r;
  r.operation = std::string("GetStreamGop ") + (target_only ? "Target" : "Full");
  if (!reader_) {
    r.message = "no reader - Seek or OpenFile first";
    return r;
  }
  auto chunk = worker_->GetStreamGop(target_only ? kArchiveChunkReadTarget : kArchiveChunkReadFull, reader_);
  if (chunk) {
    r.chunk_begin_ms = chunk->GetChunkBeginTime();
    r.chunk_end_ms = chunk->GetChunkEndTime();
    size_t group = group_counter_++;
    for (auto b = chunk->PopQueue(); b != nullptr; b = chunk->PopQueue())
      r.records.push_back(MakeRecord(b, r.records.size(), group));
    r.ok = true;
    r.message = std::to_string(r.records.size()) + " packets";
  } else {
    r.message = "returned null";
  }
  r.elapsed_ms = sw.ElapsedMs();
  FillPosition(r);
  return r;
}

ReadResult ArchiveReaderSession::GetChunk(bool target_only) {
  Stopwatch sw;
  ReadResult r;
  r.operation = std::string("GetStreamChunk ") + (target_only ? "Target" : "Full");
  if (!reader_) {
    r.message = "no reader - Seek or OpenFile first";
    return r;
  }
  auto chunk = worker_->GetStreamChunk(target_only ? kArchiveChunkReadTarget : kArchiveChunkReadFull, reader_);
  if (chunk) {
    r.chunk_begin_ms = chunk->GetChunkBeginTime();
    r.chunk_end_ms = chunk->GetChunkEndTime();
    size_t group = group_counter_++;
    for (auto b = chunk->PopQueue(); b != nullptr; b = chunk->PopQueue())
      r.records.push_back(MakeRecord(b, r.records.size(), group));
    r.ok = true;
    r.message = std::to_string(r.records.size()) + " packets";
  } else {
    r.message = "returned null";
  }
  r.elapsed_ms = sw.ElapsedMs();
  FillPosition(r);
  return r;
}

ReadResult ArchiveReaderSession::NearestFiles(uint64_t time_ms, bool next, bool include_current) {
  Stopwatch sw;
  ReadResult r;
  r.operation = std::string("GetNearestFileNames ") + (next ? "Next " : "Prev ") + std::to_string(time_ms);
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

ReadResult ArchiveReaderSession::TimeInfo(uint64_t begin_ms, uint64_t end_ms) {
  Stopwatch sw;
  ReadResult r;
  r.operation = "GetSearchFile/GetTimeInfo " + std::to_string(begin_ms) + " ~ " + std::to_string(end_ms);
  PnxMediaTime begin, end;
  begin.FromMilliSeconds(begin_ms);
  end.FromMilliSeconds(end_ms);
  auto files = worker_->GetSearchFile(config_.channel_id, begin, end);
  for (auto& [profile, entries] : files) {
    for (const auto& e : entries)
      r.files.push_back({WideToUtf8(e.file_path.filename().wstring()), WideToUtf8(e.file_path.wstring()), 0,
                         WideToUtf8(e.drive.wstring()), profile.ToString()});
    auto times = worker_->GetTimeInfo(entries, begin, end, profile);
    for (const auto& t : times) {
      if (t)
        r.ranges.push_back({WideToUtf8(t->drive.wstring()), t->profile_type.ToString(), t->begin_time, t->end_time});
    }
  }
  r.ok = !r.files.empty();
  r.message = std::to_string(r.files.size()) + " file(s), " + std::to_string(r.ranges.size()) + " range(s)";
  r.elapsed_ms = sw.ElapsedMs();
  return r;
}

ReadResult ArchiveReaderSession::SeekAndRead(uint64_t time_ms, bool next, size_t max_frames) {
  Stopwatch sw;
  ReadResult r = Seek(time_ms, next);
  r.operation = std::string("Seek+Read ") + (next ? "Next " : "Prev ") + std::to_string(time_ms) + " max " + std::to_string(max_frames);
  if (!r.ok) {
    r.elapsed_ms = sw.ElapsedMs();
    return r;
  }
  size_t video = 0;
  size_t calls = 0;
  while (video < max_frames) {
    auto data = worker_->GetNextData(kArchiveTypeNone, reader_);
    if (!data)
      break;
    ++calls;
    size_t before = r.records.size();
    AppendRecords(*data, group_counter_++, r.records);
    for (size_t i = before; i < r.records.size(); ++i)
      video += r.records[i].IsVideo() ? 1 : 0;
  }
  r.message += "; " + std::to_string(calls) + " GetNextData call(s), " + std::to_string(video) + " video frame(s)" +
               (video < max_frames ? " (end of data)" : "");
  r.elapsed_ms = sw.ElapsedMs();
  FillPosition(r);
  return r;
}

}  // namespace tester
