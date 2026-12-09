#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tester {

struct RecordedRange {
  uint64_t begin_ms = 0;
  uint64_t end_ms = 0;
  bool operator==(const RecordedRange&) const = default;
};

struct ChannelTimeline {
  std::string channel_id;
  std::vector<RecordedRange> ranges;
  uint64_t oldest_ms = 0;
  uint64_t latest_ms = 0;
  std::string error;
};

std::vector<RecordedRange> NormalizeRanges(std::vector<RecordedRange> ranges, uint64_t merge_gap_ms = 0);
std::vector<RecordedRange> IntersectRanges(const std::vector<RecordedRange>& a, const std::vector<RecordedRange>& b);
std::vector<RecordedRange> CommonRanges(const std::vector<ChannelTimeline>& channels);
bool ContainsTime(const std::vector<RecordedRange>& ranges, uint64_t ms);
std::optional<uint64_t> NearestRecorded(const std::vector<RecordedRange>& ranges, uint64_t ms);

}  // namespace tester
