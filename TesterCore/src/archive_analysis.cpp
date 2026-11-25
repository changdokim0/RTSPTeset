#include "tester/archive_analysis.h"

#include <algorithm>
#include <limits>

namespace tester {

size_t AnalysisReport::CountIssues(Severity s) const {
  return static_cast<size_t>(std::count_if(issues.begin(), issues.end(), [s](const Issue& i) { return i.severity == s; }));
}

const char* SeverityName(Severity s) {
  switch (s) {
    case Severity::Error: return "Error";
    case Severity::Warning: return "Warning";
    default: return "Info";
  }
}

AnalysisReport Analyze(const std::vector<FrameRecord>& records, const AnalysisOptions& options) {
  AnalysisReport rep;
  rep.total = records.size();
  if (records.empty())
    return rep;

  auto add = [&rep](Severity s, size_t idx, std::string msg) { rep.issues.push_back({s, idx, std::move(msg)}); };

  rep.first_ms = std::numeric_limits<uint64_t>::max();
  bool have_video = false;
  bool first_video_checked = false;
  uint64_t prev_video_ts = 0;
  uint64_t first_video_ts = 0, last_video_ts = 0;
  Pnx::Media::VideoCodecType prev_codec = Pnx::Media::VideoCodecType::Unknown;
  uint16_t prev_w = 0, prev_h = 0;
  GopInfo gop;
  bool in_gop = false;

  for (const auto& r : records) {
    rep.total_bytes += r.packet_size;
    rep.first_ms = std::min(rep.first_ms, r.timestamp_ms);
    rep.last_ms = std::max(rep.last_ms, r.timestamp_ms);

    switch (r.kind) {
      case RecordKind::Video: ++rep.video; break;
      case RecordKind::Audio: ++rep.audio; break;
      case RecordKind::Meta: ++rep.meta; break;
      default: ++rep.other; break;
    }

    if (r.packet_size == 0)
      add(Severity::Error, r.index, "packet size is 0");
    if (r.timestamp_ms == 0)
      add(Severity::Error, r.index, "timestamp is 0");

    if (!r.IsVideo())
      continue;

    if (!first_video_checked) {
      first_video_checked = true;
      if (!r.IsKeyFrame())
        add(Severity::Warning, r.index, "first video frame is not an I-frame");
    }
    if (r.frame_type == Pnx::Media::VideoFrameType::Unknown)
      add(Severity::Warning, r.index, "unknown video frame type");
    if (r.codec == Pnx::Media::VideoCodecType::Unknown)
      add(Severity::Warning, r.index, "unknown video codec");

    if (have_video) {
      if (r.timestamp_ms < prev_video_ts) {
        add(Severity::Error, r.index,
            "video timestamp went backwards by " + std::to_string(prev_video_ts - r.timestamp_ms) + " ms");
      } else if (r.timestamp_ms == prev_video_ts) {
        add(Severity::Warning, r.index, "duplicate video timestamp");
      } else if (r.timestamp_ms - prev_video_ts > options.gap_threshold_ms) {
        add(Severity::Warning, r.index, "video gap of " + std::to_string(r.timestamp_ms - prev_video_ts) + " ms");
      }
      if (r.codec != prev_codec)
        add(Severity::Info, r.index, std::string("codec changed ") + CodecName(prev_codec) + " -> " + CodecName(r.codec));
      if (r.width != prev_w || r.height != prev_h)
        add(Severity::Info, r.index,
            "resolution changed " + std::to_string(prev_w) + "x" + std::to_string(prev_h) + " -> " + std::to_string(r.width) + "x" +
                std::to_string(r.height));
    } else {
      first_video_ts = r.timestamp_ms;
    }
    have_video = true;
    prev_video_ts = r.timestamp_ms;
    last_video_ts = std::max(last_video_ts, r.timestamp_ms);
    prev_codec = r.codec;
    prev_w = r.width;
    prev_h = r.height;

    if (r.IsKeyFrame()) {
      ++rep.key_frames;
      if (in_gop)
        rep.gops.push_back(gop);
      gop = GopInfo{r.index, 1, r.timestamp_ms, r.timestamp_ms};
      in_gop = true;
    } else if (in_gop) {
      ++gop.frame_count;
      gop.end_ms = r.timestamp_ms;
    }
  }
  if (in_gop)
    rep.gops.push_back(gop);

  if (rep.first_ms == std::numeric_limits<uint64_t>::max())
    rep.first_ms = 0;

  if (!rep.gops.empty()) {
    rep.min_gop = std::numeric_limits<size_t>::max();
    size_t sum = 0;
    for (const auto& g : rep.gops) {
      rep.min_gop = std::min(rep.min_gop, g.frame_count);
      rep.max_gop = std::max(rep.max_gop, g.frame_count);
      sum += g.frame_count;
    }
    rep.avg_gop = static_cast<double>(sum) / rep.gops.size();
  }
  if (rep.video > 1 && last_video_ts > first_video_ts)
    rep.video_fps = (rep.video - 1) * 1000.0 / static_cast<double>(last_video_ts - first_video_ts);

  return rep;
}

}  // namespace tester
