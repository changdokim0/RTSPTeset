#pragma once
// Drives archive_manager's ReaderWorker the way the server does (Seek -> GetNextData /
// GetStreamGop ...) so each call can be exercised and inspected individually.
// archive_manager itself is used as-is; this class only calls its public API.
//
// Not thread-safe: run one operation at a time (the UI does this on a worker thread).

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "tester/frame_record.h"

class ReaderWorker;
class ReaderObject;

namespace tester {

struct ReaderConfig {
  std::string base_directory;       // UTF-8
  std::vector<std::string> drives;  // UTF-8, e.g. "E:"
  std::string channel_id;
  int profile = 1;  // MediaProfile::EProfile
};

// Data type filter for GetNextData (maps to ArchiveType).
enum class ReadDataType { All = 0, Video, Audio, Meta };
const char* ReadDataTypeName(ReadDataType t);

struct FileEntry {
  std::string name;
  std::string path;
  uint64_t timestamp_ms = 0;
  std::string drive;
  std::string profile;
};

struct TimeRange {
  std::string drive;
  std::string profile;
  uint64_t begin_ms = 0;
  uint64_t end_ms = 0;
};

struct ReadResult {
  std::string operation;  // human readable description of the call
  bool ok = false;
  std::string message;
  double elapsed_ms = 0.0;
  std::vector<FrameRecord> records;
  std::vector<FileEntry> files;
  std::vector<TimeRange> ranges;
  uint64_t chunk_begin_ms = 0;
  uint64_t chunk_end_ms = 0;
  uint64_t position_ms = 0;  // ReaderObject::GetCurrentPositionTime() after the call
  std::string current_file;
};

class ArchiveReaderSession {
 public:
  explicit ArchiveReaderSession(ReaderConfig config);
  ~ArchiveReaderSession();
  ArchiveReaderSession(const ArchiveReaderSession&) = delete;
  ArchiveReaderSession& operator=(const ArchiveReaderSession&) = delete;

  const ReaderConfig& Config() const { return config_; }

  // Same logic as the server-side ArchiveL::Seek wrapper.
  ReadResult Seek(uint64_t time_ms, bool next);
  // Open one specific file instead of seeking by channel/time.
  ReadResult OpenFile(const std::string& utf8_path, uint64_t time_ms);
  // Calls GetNextData `calls` times (stops early at end of data).
  ReadResult GetNext(ReadDataType type, int calls);
  ReadResult GetGop(bool target_only);
  ReadResult GetChunk(bool target_only);
  ReadResult NearestFiles(uint64_t time_ms, bool next, bool include_current);
  ReadResult TimeInfo(uint64_t begin_ms, uint64_t end_ms);
  // Seek, then GetNextData until `max_frames` video frames are read or data ends.
  ReadResult SeekAndRead(uint64_t time_ms, bool next, size_t max_frames);

  bool HasReader() const { return reader_ != nullptr; }

 private:
  ReaderConfig config_;
  std::unique_ptr<ReaderWorker> worker_;
  std::shared_ptr<ReaderObject> reader_;
  size_t group_counter_ = 0;

  void FillPosition(ReadResult& r) const;
  bool SeekImpl(uint64_t time_ms, bool next, std::string& log);
};

}  // namespace tester
