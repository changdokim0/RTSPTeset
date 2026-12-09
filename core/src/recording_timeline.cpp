#include "tester/recording_timeline.h"

#include <algorithm>

namespace tester {

std::vector<RecordedRange> NormalizeRanges(std::vector<RecordedRange> ranges, uint64_t merge_gap_ms) {
  std::erase_if(ranges, [](const RecordedRange& r) { return r.begin_ms == 0 || r.end_ms <= r.begin_ms; });
  std::sort(ranges.begin(), ranges.end(), [](const RecordedRange& a, const RecordedRange& b) { return a.begin_ms < b.begin_ms; });
  std::vector<RecordedRange> out;
  for (const auto& r : ranges) {
    if (!out.empty() && r.begin_ms <= out.back().end_ms + merge_gap_ms)
      out.back().end_ms = std::max(out.back().end_ms, r.end_ms);
    else
      out.push_back(r);
  }
  return out;
}

std::vector<RecordedRange> IntersectRanges(const std::vector<RecordedRange>& a, const std::vector<RecordedRange>& b) {
  std::vector<RecordedRange> out;
  size_t i = 0, j = 0;
  while (i < a.size() && j < b.size()) {
    const uint64_t begin = std::max(a[i].begin_ms, b[j].begin_ms);
    const uint64_t end = std::min(a[i].end_ms, b[j].end_ms);
    if (begin < end)
      out.push_back({begin, end});
    if (a[i].end_ms < b[j].end_ms)
      ++i;
    else
      ++j;
  }
  return out;
}

std::vector<RecordedRange> CommonRanges(const std::vector<ChannelTimeline>& channels) {
  std::optional<std::vector<RecordedRange>> common;
  for (const auto& c : channels) {
    if (!c.error.empty())
      continue;
    common = common ? IntersectRanges(*common, c.ranges) : c.ranges;
  }
  return common.value_or(std::vector<RecordedRange>{});
}

bool ContainsTime(const std::vector<RecordedRange>& ranges, uint64_t ms) {
  return std::any_of(ranges.begin(), ranges.end(), [ms](const RecordedRange& r) { return r.begin_ms <= ms && ms < r.end_ms; });
}

std::optional<uint64_t> NearestRecorded(const std::vector<RecordedRange>& ranges, uint64_t ms) {
  std::optional<uint64_t> best;
  uint64_t best_distance = 0;
  for (const auto& r : ranges) {
    if (r.begin_ms <= ms && ms < r.end_ms)
      return ms;
    const uint64_t candidate = ms < r.begin_ms ? r.begin_ms : r.end_ms - 1;
    const uint64_t distance = ms < candidate ? candidate - ms : ms - candidate;
    if (!best || distance < best_distance) {
      best = candidate;
      best_distance = distance;
    }
  }
  return best;
}

}  // namespace tester
