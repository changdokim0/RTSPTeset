#pragma once
// Stream measurement building blocks for RTSP tests. Pure (no sockets, no clocks): every
// function takes the data and the time it needs, so it can be unit tested and reused by any
// RTSP test (load test, single-session feature tests, ...).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace tester {

// ---- RTP ----

struct RtpHeader {
  uint8_t payload_type = 0;
  bool marker = false;
  uint16_t sequence = 0;
  uint32_t timestamp = 0;
  uint32_t ssrc = 0;
};
// Parses the fixed 12-byte RTP header (version must be 2).
std::optional<RtpHeader> ParseRtpHeader(const uint8_t* data, size_t size);

// Counts loss / reordering / duplicates from RTP sequence numbers (16-bit, wraps).
// A packet that arrives late for a gap already counted as lost is moved from `lost` to `reordered`.
// A jump of kResyncDistance or more (stream restart, new SSRC) starts over and is counted in `resyncs`.
class RtpSequenceTracker {
 public:
  static constexpr int kResyncDistance = 3000;
  void Add(uint16_t sequence);
  void Reset() { *this = RtpSequenceTracker(); }
  // New connection: the next packet is a new baseline, the counters keep their totals.
  void Rebase() { started_ = false; }

  uint64_t received = 0;
  uint64_t lost = 0;
  uint64_t reordered = 0;
  uint64_t duplicates = 0;
  uint64_t resyncs = 0;
  double LossRate() const { return received + lost ? static_cast<double>(lost) / static_cast<double>(received + lost) : 0.0; }

 private:
  bool started_ = false;
  uint16_t highest_ = 0;
};

// ---- frames ----

// True for frames that start a GOP: H.264 IDR / SPS, H.265 IRAP / VPS / SPS, every JPEG frame.
// `codec` is the SDP codec name ("H264", "H265", "JPEG", ...). Annex-B start codes are searched;
// a buffer without one is taken as a single NAL unit.
bool IsKeyFrame(std::string_view codec, const uint8_t* data, size_t size);

struct FrameStreamStats {
  uint64_t frames = 0;
  uint64_t bytes = 0;
  uint64_t key_frames = 0;
  double fps = 0;               // last completed window (>= 1 s)
  double mbps = 0;              // last completed window
  double key_interval_ms = 0;   // between the last two key frames (wall clock)
  uint64_t gop_frames = 0;      // frames in the last complete GOP
  int64_t last_media_ms = 0;
  uint64_t ts_backwards = 0;    // media timestamp went backwards
  uint64_t ts_gaps = 0;         // media timestamp jumped forward by more than kGapMs
  double jitter_ms = 0;         // RFC 3550 style: arrival interval vs media interval, smoothed 1/16
};

// Accumulates FrameStreamStats from (arrival time, media timestamp, size, key) per frame.
class FrameProbe {
 public:
  static constexpr int64_t kGapMs = 1000;
  void Add(double arrival_ms, int64_t media_ms, size_t bytes, bool key);
  const FrameStreamStats& Stats() const { return s_; }
  // New connection: timestamps / intervals start over (no false gap), totals are kept.
  void Rebase() {
    have_prev_ = false;
    last_key_arrival_ = -1;
    frames_since_key_ = 0;
    window_frames_ = window_bytes_ = 0;
  }
  // Rates of a stream that stopped delivering: the window never completes, so report 0.
  FrameStreamStats StatsAt(double now_ms) const;

 private:
  FrameStreamStats s_;
  bool have_prev_ = false;
  double prev_arrival_ = 0;
  double window_start_ = 0;
  uint64_t window_frames_ = 0, window_bytes_ = 0;
  double last_key_arrival_ = -1;
  uint64_t frames_since_key_ = 0;
};

// ---- load pacing ----

// How many new connections may start now. `per_second` <= 0: no rate limit. `max_in_flight` <= 0:
// no concurrency limit. Rate: connection k (0-based) may start at k / per_second seconds.
int ConnectsAllowed(double elapsed_s, int started, int in_flight, double per_second, int max_in_flight);

// ONVIF replay clock time for "Range: clock=..." (UTC): 20261125T080000.000Z
std::string FormatOnvifClock(uint64_t epoch_ms);

}  // namespace tester
