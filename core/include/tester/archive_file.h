#pragma once
// Loads every packet of a single archive (.dat) file through archive_manager's
// ReaderObject, the same way the old "File Loader" tab did, but with error checks.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "tester/frame_record.h"

namespace tester {

struct FileLoadResult {
  bool ok = false;
  std::string message;
  double elapsed_ms = 0.0;
  bool truncated = false;  // stopped at max_records
  uint64_t file_size = 0;
};

class ArchiveFile {
 public:
  // `utf8_path` may contain non-ASCII characters. `profile` is a MediaProfile::EProfile value.
  // Never throws: an exception from archive_manager is reported in the result message.
  FileLoadResult Load(const std::string& utf8_path, int profile, uint64_t max_records);

  const std::string& Path() const { return path_; }
  const std::vector<FrameRecord>& Records() const { return records_; }
  bool Empty() const { return records_.empty(); }

  // Index of the I-frame that starts the GOP containing `record` (video only).
  std::optional<size_t> FindGopStart(size_t record) const;
  // Video records to feed a decoder to reconstruct `record`: GOP start .. record.
  std::vector<size_t> DecodeChain(size_t record) const;
  // Record whose timestamp is closest to `epoch_ms`.
  std::optional<size_t> FindNearest(uint64_t epoch_ms) const;

 private:
  FileLoadResult LoadImpl(const std::string& utf8_path, int profile, uint64_t max_records);  // may throw (archive_manager)

  std::string path_;
  std::vector<FrameRecord> records_;
};

// Shared helpers (also used for reader-session results).
std::optional<size_t> FindGopStart(const std::vector<FrameRecord>& records, size_t record);
std::vector<size_t> DecodeChain(const std::vector<FrameRecord>& records, size_t record);

}  // namespace tester
