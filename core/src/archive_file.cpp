#include "tester/archive_file.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <typeinfo>

#include "reader_object.h"
#include "tester/time_util.h"

namespace tester {

std::optional<size_t> FindGopStart(const std::vector<FrameRecord>& records, size_t record) {
  if (record >= records.size() || !records[record].IsVideo())
    return std::nullopt;
  for (size_t i = record + 1; i-- > 0;) {
    if (records[i].IsKeyFrame())
      return i;
  }
  return std::nullopt;
}

std::vector<size_t> DecodeChain(const std::vector<FrameRecord>& records, size_t record) {
  std::vector<size_t> chain;
  auto start = FindGopStart(records, record);
  if (!start)
    return chain;
  const auto codec = records[record].codec;
  for (size_t i = *start; i <= record; ++i) {
    if (records[i].IsVideo() && records[i].codec == codec)
      chain.push_back(i);
  }
  return chain;
}

FileLoadResult ArchiveFile::LoadImpl(const std::string& utf8_path, int profile, uint64_t max_records) {
  FileLoadResult result;
  const auto t0 = std::chrono::steady_clock::now();
  records_.clear();
  path_ = utf8_path;

  std::error_code ec;
  result.file_size = std::filesystem::file_size(std::filesystem::path(Utf8ToWide(utf8_path)), ec);
  if (ec) {
    result.message = "cannot access file: " + ec.message();
    return result;
  }

  auto reader = std::make_shared<ReaderObject>(MediaProfile(profile));
  if (!reader->FileOpen(Utf8ToAcp(utf8_path))) {
    result.message = "ReaderObject::FileOpen failed";
    return result;
  }
  if (!reader->ParseMainHeader()) {
    result.message = "ReaderObject::ParseMainHeader failed";
    return result;
  }
  if (!reader->LoadDataByIndex(0, ArchiveReadType::kArchiveReadNext)) {
    result.message = "ReaderObject::LoadDataByIndex(0, Next) failed";
    return result;
  }

  size_t group = 0;
  while (true) {
    auto buffers = reader->GetNextData(ArchiveType::kArchiveTypeFrameVideo);
    if (!buffers)
      break;
    AppendRecords(*buffers, group++, records_);
    if (max_records > 0 && records_.size() >= max_records) {
      result.truncated = true;
      break;
    }
  }

  result.ok = true;
  result.elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  result.message = std::to_string(records_.size()) + " records in " + std::to_string(group) + " groups";
  if (result.truncated)
    result.message += " (stopped at max_records)";
  return result;
}

std::optional<size_t> ArchiveFile::FindGopStart(size_t record) const { return tester::FindGopStart(records_, record); }

std::vector<size_t> ArchiveFile::DecodeChain(size_t record) const { return tester::DecodeChain(records_, record); }

std::optional<size_t> ArchiveFile::FindNearest(uint64_t epoch_ms) const {
  if (records_.empty())
    return std::nullopt;
  size_t best = 0;
  uint64_t best_diff = UINT64_MAX;
  for (const auto& r : records_) {
    uint64_t diff = r.timestamp_ms > epoch_ms ? r.timestamp_ms - epoch_ms : epoch_ms - r.timestamp_ms;
    if (diff < best_diff) {
      best_diff = diff;
      best = r.index;
    }
  }
  return best;
}

}  // namespace tester

namespace tester {

FileLoadResult ArchiveFile::Load(const std::string& utf8_path, int profile, uint64_t max_records) {
  std::string what;
  try {
    return LoadImpl(utf8_path, profile, max_records);
  } catch (const std::exception& e) {
    what = std::string(typeid(e).name()) + ": " + e.what();
  } catch (...) {
    what = "unknown (non-std) exception";
  }
  FileLoadResult r;
  r.ok = false;
  r.message = "EXCEPTION thrown by archive_manager - " + what;
  r.truncated = !records_.empty();  // records read before the exception are kept
  return r;
}

}  // namespace tester
