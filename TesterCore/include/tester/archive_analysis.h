#pragma once
// Pure checks over a list of FrameRecords: GOP structure, timestamp order, gaps, etc.

#include <cstdint>
#include <string>
#include <vector>

#include "tester/frame_record.h"

namespace tester {

struct AnalysisOptions {
  uint64_t gap_threshold_ms = 1000;  // video gap larger than this is reported
};

struct GopInfo {
  size_t start_record = 0;  // record index of the I-frame
  size_t frame_count = 0;   // video frames in the GOP (I + P)
  uint64_t begin_ms = 0;
  uint64_t end_ms = 0;
};

enum class Severity { Info, Warning, Error };

struct Issue {
  Severity severity = Severity::Info;
  size_t record_index = 0;
  std::string message;
};

struct AnalysisReport {
  size_t total = 0, video = 0, audio = 0, meta = 0, other = 0;
  size_t key_frames = 0;
  uint64_t first_ms = 0, last_ms = 0;
  uint64_t total_bytes = 0;
  double video_fps = 0.0;  // video frames / video duration
  std::vector<GopInfo> gops;
  size_t min_gop = 0, max_gop = 0;
  double avg_gop = 0.0;
  std::vector<Issue> issues;

  size_t CountIssues(Severity s) const;
};

AnalysisReport Analyze(const std::vector<FrameRecord>& records, const AnalysisOptions& options = {});

const char* SeverityName(Severity s);

}  // namespace tester
