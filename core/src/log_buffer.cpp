#include "tester/log_buffer.h"

#include "blaze_logger.h"

namespace tester {

void LogBuffer::sink_it_(const spdlog::details::log_msg& msg) {
  spdlog::memory_buf_t buf;
  formatter_->format(msg, buf);
  std::string text(buf.data(), buf.size());
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
    text.pop_back();

  std::lock_guard<std::mutex> lock(entries_mtx_);
  entries_.push_back({msg.level, std::move(text)});
  while (entries_.size() > capacity_)
    entries_.pop_front();
  ++version_;
}

uint64_t LogBuffer::CopyIfChanged(uint64_t version, std::vector<LogEntry>& out) const {
  std::lock_guard<std::mutex> lock(entries_mtx_);
  if (version != version_)
    out.assign(entries_.begin(), entries_.end());
  return version_;
}

void LogBuffer::Clear() {
  std::lock_guard<std::mutex> lock(entries_mtx_);
  entries_.clear();
  ++version_;
}

std::shared_ptr<LogBuffer> InstallLogBuffer(size_t capacity) {
  auto sink = std::make_shared<LogBuffer>(capacity);
  sink->set_pattern("[%H:%M:%S.%e] [%l] (%t) [%s:%#] %v");
  sink->set_level(spdlog::level::trace);
  if (auto logger = BlazeLogger::GetInstance().GetLogger())
    logger->sinks().push_back(sink);
  return sink;
}

}  // namespace tester
