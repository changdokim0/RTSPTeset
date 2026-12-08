#pragma once
// Stream measurement building blocks for RTSP tests. Pure (no sockets, no clocks): every
// function takes the data and the time it needs, so it can be unit tested and reused by any
// RTSP test (load test, single-session feature tests, ...).

#include <cstddef>
#include <cstdint>
#include <deque>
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
// Offset of the payload: after the fixed header, the CSRCs and the header extension.
std::optional<size_t> RtpPayloadOffset(const uint8_t* data, size_t size);
// The payload holds several NAL units (H.264 STAP / MTAP, H.265 AP): the library calls the frame
// callback once per NAL unit, all after the packet's RTP callback.
bool IsAggregationPayload(std::string_view codec, const uint8_t* payload, size_t size);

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
bool IsParameterSetsOnly(std::string_view codec, const uint8_t* data, size_t size);

// The library calls the frame callback once per NAL unit for H.264 / H.265: parameter sets, SEI and
// every slice separately (one picture = several callbacks, all with the picture's timestamp). This
// tells which callback starts a new picture: a new timestamp, or a first slice (first_mb_in_slice 0 /
// first_slice_segment_in_pic_flag) while the current picture already has a slice. Other codecs: the
// library hands over whole frames, so every callback is a picture.
class PictureSplitter {
 public:
  bool StartsPicture(std::string_view codec, int64_t media_ms, const uint8_t* data, size_t size);
  void Reset() { open_ = has_slice_ = false; }

 private:
  bool open_ = false;
  int64_t media_ms_ = 0;
  bool has_slice_ = false;
};

struct FrameStreamStats {
  uint64_t frames = 0;          // pictures (the NAL units of one picture count once)
  uint64_t bytes = 0;
  uint64_t key_frames = 0;
  double fps = 0;               // pictures per second of media time over the rate window
  double mbps = 0;              // over the rate window
  double rate_window_ms = 0;    // media time the rates cover (whole GOPs when possible)
  double key_interval_ms = 0;   // between the last two key frames (wall clock)
  uint64_t gop_frames = 0;      // frames in the last complete GOP
  int64_t last_media_ms = 0;
  uint64_t ts_backwards = 0;    // media timestamp went backwards
  uint64_t ts_gaps = 0;         // media timestamp jumped forward by more than kGapMs
  double jitter_ms = 0;         // RFC 3550 style: arrival interval vs media interval, smoothed 1/16
};

// Accumulates FrameStreamStats per picture: Add() for its first data, AddToFrame() for the rest.
//
// fps / Mbps are measured on media time (the stream's own timestamps), not on arrival time: arrival
// jitter (network, receive threads of many sessions) does not move them, while pictures the sender
// left out still lower them. The window is whole GOPs (key frame to key frame, at least
// kMinRateWindowMs), so the large key frames do not make Mbps rise and fall either; it is updated at
// every key frame. Before the first such window, and for GOPs longer than kMaxRateWindowMs or streams
// without key frames, a sliding window of up to kMinRateWindowMs is used.
class FrameProbe {
 public:
  static constexpr int64_t kGapMs = 1000;
  static constexpr int64_t kMinRateWindowMs = 4000;
  static constexpr int64_t kMaxRateWindowMs = 10000;
  static constexpr int64_t kFirstRateMs = 1000;  // the first rates need this much media time

  // A new picture (its first data).
  void Add(double arrival_ms, int64_t media_ms, size_t bytes, bool key);
  // More data of the picture last added: further NAL units (parameter sets, SEI, slices).
  void AddToFrame(size_t bytes, bool key);
  const FrameStreamStats& Stats() const { return s_; }
  // New connection: timestamps / intervals start over (no false gap), totals are kept.
  void Rebase();
  // Rates of a stream that stopped delivering are reported as 0.
  FrameStreamStats StatsAt(double now_ms) const;

 private:
  struct Picture {
    int64_t media_ms = 0;
    uint64_t bytes = 0;
    bool key = false;
  };
  void MarkKey(double arrival_ms, bool counted);
  void RestartWindow();
  // Rates over the complete pictures (all but the current one) from `first` on, up to `end_ms`.
  void SetRates(size_t first, int64_t end_ms);
  void UpdateAlignedRates();  // the current picture is a key frame
  void UpdateSlidingRates();

  FrameStreamStats s_;
  bool have_prev_ = false;
  double prev_arrival_ = 0;
  double cur_arrival_ = 0;
  double last_key_arrival_ = -1;
  uint64_t frames_since_key_ = 0;  // pictures of the current GOP, the current picture included
  std::deque<Picture> pictures_;   // last kMaxRateWindowMs of media time; back() is the current picture
  bool have_aligned_ = false;
  int64_t aligned_end_ms_ = 0;     // end of the last whole-GOP window
};

// ---- load pacing ----

// How many new connections may start now. `per_second` <= 0: no rate limit. `max_in_flight` <= 0:
// no concurrency limit. Rate: connection k (0-based) may start at k / per_second seconds.
int ConnectsAllowed(double elapsed_s, int started, int in_flight, double per_second, int max_in_flight);

// ONVIF replay clock time for "Range: clock=..." (UTC): 20261125T080000.000Z
std::string FormatOnvifClock(uint64_t epoch_ms);

}  // namespace tester
