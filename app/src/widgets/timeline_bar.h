#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "imgui.h"
#include "tester/recording_timeline.h"

namespace ui {

struct TimelineRow {
  std::string label;
  std::vector<tester::RecordedRange> ranges;
  ImU32 color = 0;
  std::string error;
};

struct TimelineWindow {
  uint64_t begin_ms = 0;
  uint64_t end_ms = 0;
};

std::optional<uint64_t> TimelineBar(const char* id, const std::vector<TimelineRow>& rows, TimelineWindow& window, std::optional<uint64_t> cursor_ms);

}  // namespace ui
