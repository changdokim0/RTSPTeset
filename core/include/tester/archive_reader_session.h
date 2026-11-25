#pragma once
// Exercises archive_manager's read path through the same entry point the server uses:
// ArchiveManager::getInstance() (Seek / GetNextData / GetPrevData / GetStreamGop / GetStreamChunk /
// GetRecordTime / GetArchiveSize). archive_manager itself is used as-is.
//
// ArchiveManager is a process-wide singleton, so all sessions share its save path and drives;
// a session (re)applies its configuration to the singleton before each call.
// Not thread-safe: run one operation at a time (the UI does this on a worker thread).
// No method throws: exceptions from archive_manager are reported in ReadResult::exception.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "tester/frame_record.h"

class ArchiveManager;
class ReaderObject;

namespace tester {

struct ReaderConfig {
  std::string base_directory;       // UTF-8, ArchiveManager::SetSavePath()
  std::vector<std::string> drives;  // UTF-8, ArchiveManager::AddDevice(), e.g. "E:"
  std::string channel_id;
  int profile = 1;  // MediaProfile::EProfile
};

// Data type filter for GetNextData / GetPrevData (maps to ArchiveType).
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
  uint64_t size_bytes = 0;    // GetArchiveSize
  uint64_t recording_ms = 0;  // GetArchiveSize
  // Video frames needed to decode `records` but not part of them: when the first video record is a
  // P-frame, the GOP from its I-frame up to (not including) that record. Fetched with a separate
  // ReaderObject, so the reader under test is not moved. Used only for decoding / preview.
  std::vector<FrameRecord> decode_prefix;
  // Guidance for the user (e.g. why a Seek found nothing / what to call next).
  std::string hint;
  // Filled when a Seek finds no data: start times (epoch ms) of the nearest recording files
  // before / after the requested time (0 = none).
  uint64_t suggest_prev_ms = 0;
  uint64_t suggest_next_ms = 0;
  // When the configured profile cannot match (Auto), the profile the suggestions were found with.
  int suggest_profile = 0;
  // Set when archive_manager threw instead of returning a failure (type: what()).
  // The call is reported as failed; the exception never escapes the session.
  std::string exception;
};

class ArchiveReaderSession {
 public:
  explicit ArchiveReaderSession(ReaderConfig config);
  ~ArchiveReaderSession();
  ArchiveReaderSession(const ArchiveReaderSession&) = delete;
  ArchiveReaderSession& operator=(const ArchiveReaderSession&) = delete;

  const ReaderConfig& Config() const { return config_; }

  // ---- ArchiveManager API ----
  ReadResult Seek(uint64_t time_ms, bool next);
  // Calls GetNextData `calls` times (stops early at end of data).
  ReadResult GetNext(ReadDataType type, int calls);
  ReadResult GetPrev(ReadDataType type);
  ReadResult GetGop(bool target_only);
  ReadResult GetChunk(bool target_only);
  // Seek, then GetNextData until `max_frames` video frames are read or data ends.
  ReadResult SeekAndRead(uint64_t time_ms, bool next, size_t max_frames);
  ReadResult RecordTime(uint64_t begin_ms, uint64_t end_ms);
  ReadResult ArchiveSize(uint64_t begin_ms, uint64_t end_ms);

  // ---- Low level (no ArchiveManager equivalent) ----
  // Open one specific file with ReaderObject; later GetNext/GetGop calls continue from it.
  ReadResult OpenFile(const std::string& utf8_path, uint64_t time_ms);
  ReadResult NearestFiles(uint64_t time_ms, bool next, bool include_current);

  bool HasReader() const { return reader_ != nullptr; }

 private:
  ReaderConfig config_;
  std::shared_ptr<ReaderObject> reader_;
  size_t group_counter_ = 0;
  unsigned char cseq_ = 0;

  void FillPosition(ReadResult& r) const;
  void SuggestNearest(uint64_t time_ms, ReadResult& r) const;
  void AttachDecodePrefix(ReadResult& r) const;

  // Unguarded implementations; the public methods wrap them and turn exceptions into results.
  ReadResult SeekImpl(uint64_t time_ms, bool next);
  ReadResult GetNextImpl(ReadDataType type, int calls);
  ReadResult GetPrevImpl(ReadDataType type);
  ReadResult GetGopImpl(bool target_only);
  ReadResult GetChunkImpl(bool target_only);
  ReadResult SeekAndReadImpl(uint64_t time_ms, bool next, size_t max_frames);
  ReadResult RecordTimeImpl(uint64_t begin_ms, uint64_t end_ms);
  ReadResult ArchiveSizeImpl(uint64_t begin_ms, uint64_t end_ms);
  ReadResult OpenFileImpl(const std::string& utf8_path, uint64_t time_ms);
  ReadResult NearestFilesImpl(uint64_t time_ms, bool next, bool include_current);
};

// Applies `cfg` (save path, drives) to the ArchiveManager singleton and returns it. Shared by every
// component that reads through ArchiveManager (reader session, player).
::ArchiveManager* AcquireArchiveManagerFor(const ReaderConfig& cfg);

// Joins ArchiveManager's worker threads (ArchiveManager::Destroy) if it was used. Call once at exit.
void ShutdownArchiveManager();

}  // namespace tester
