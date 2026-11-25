#pragma once
// In-memory spdlog sink attached to BlazeLogger so archive_manager logs (and ours)
// can be shown in the UI.

#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <spdlog/sinks/base_sink.h>

namespace tester {

struct LogEntry {
  spdlog::level::level_enum level = spdlog::level::info;
  std::string text;  // formatted line
};

class LogBuffer final : public spdlog::sinks::base_sink<std::mutex> {
 public:
  explicit LogBuffer(size_t capacity = 20000) : capacity_(capacity) {}

  // Copies the entries if they changed since `version`; returns the current version.
  uint64_t CopyIfChanged(uint64_t version, std::vector<LogEntry>& out) const;
  void Clear();

 protected:
  void sink_it_(const spdlog::details::log_msg& msg) override;
  void flush_() override {}

 private:
  size_t capacity_;
  mutable std::mutex entries_mtx_;
  std::deque<LogEntry> entries_;
  uint64_t version_ = 1;
};

// Creates the buffer and adds it to BlazeLogger's sinks. Call once at start-up,
// before any worker thread starts logging.
std::shared_ptr<LogBuffer> InstallLogBuffer(size_t capacity = 20000);

}  // namespace tester
