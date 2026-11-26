#include "tester/rtsp_probe.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace tester {

std::optional<RtpHeader> ParseRtpHeader(const uint8_t* data, size_t size) {
  if (!data || size < 12 || (data[0] >> 6) != 2)
    return std::nullopt;
  RtpHeader h;
  h.marker = (data[1] & 0x80) != 0;
  h.payload_type = data[1] & 0x7F;
  h.sequence = static_cast<uint16_t>((data[2] << 8) | data[3]);
  h.timestamp = (static_cast<uint32_t>(data[4]) << 24) | (static_cast<uint32_t>(data[5]) << 16) | (static_cast<uint32_t>(data[6]) << 8) | data[7];
  h.ssrc = (static_cast<uint32_t>(data[8]) << 24) | (static_cast<uint32_t>(data[9]) << 16) | (static_cast<uint32_t>(data[10]) << 8) | data[11];
  return h;
}

void RtpSequenceTracker::Add(uint16_t sequence) {
  ++received;
  if (!started_) {
    started_ = true;
    highest_ = sequence;
    return;
  }
  const int delta = static_cast<int16_t>(static_cast<uint16_t>(sequence - highest_));  // wrap-aware
  if (delta == 0) {
    ++duplicates;
  } else if (delta > 0 && delta < kResyncDistance) {
    lost += static_cast<uint64_t>(delta - 1);
    highest_ = sequence;
  } else if (delta < 0 && -delta < kResyncDistance) {
    ++reordered;  // late packet: it filled a gap that was counted as lost
    if (lost > 0)
      --lost;
  } else {
    ++resyncs;
    highest_ = sequence;
  }
}

namespace {

// Calls fn(nal_header_ptr, remaining) for each NAL unit in an Annex-B buffer.
template <typename Fn>
bool ForEachNal(const uint8_t* p, size_t n, Fn fn) {
  bool any = false;
  for (size_t i = 0; i + 3 <= n; ++i) {
    if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) {
      const size_t start = i + 3;
      if (start < n) {
        any = true;
        if (fn(p + start, n - start))
          return true;
      }
      i = start - 1;
    }
  }
  if (!any && n > 0)
    return fn(p, n);  // no start code: a single NAL unit
  return false;
}

}  // namespace

bool IsKeyFrame(std::string_view codec, const uint8_t* data, size_t size) {
  if (!data || size == 0)
    return false;
  if (codec == "JPEG")
    return true;
  if (codec == "H264")
    return ForEachNal(data, size, [](const uint8_t* nal, size_t) {
      const int type = nal[0] & 0x1F;
      return type == 5 || type == 7;  // IDR slice, SPS
    });
  if (codec == "H265")
    return ForEachNal(data, size, [](const uint8_t* nal, size_t) {
      const int type = (nal[0] >> 1) & 0x3F;
      return (type >= 16 && type <= 21) || type == 32 || type == 33;  // IRAP, VPS, SPS
    });
  return false;  // unknown codec: no GOP statistics
}

void FrameProbe::Add(double arrival_ms, int64_t media_ms, size_t bytes, bool key) {
  ++s_.frames;
  s_.bytes += bytes;
  if (!have_prev_) {
    window_start_ = arrival_ms;
  } else {
    const int64_t media_delta = media_ms - s_.last_media_ms;
    if (media_delta < 0)
      ++s_.ts_backwards;
    else if (media_delta > kGapMs)
      ++s_.ts_gaps;
    else {  // jitter only over normal frame intervals
      const double d = (arrival_ms - prev_arrival_) - static_cast<double>(media_delta);
      s_.jitter_ms += (std::abs(d) - s_.jitter_ms) / 16.0;
    }
  }
  if (key) {
    ++s_.key_frames;
    if (last_key_arrival_ >= 0) {
      s_.key_interval_ms = arrival_ms - last_key_arrival_;
      s_.gop_frames = frames_since_key_;
    }
    last_key_arrival_ = arrival_ms;
    frames_since_key_ = 0;
  }
  ++frames_since_key_;
  ++window_frames_;
  window_bytes_ += bytes;
  const double window = arrival_ms - window_start_;
  if (window >= 1000.0) {
    s_.fps = static_cast<double>(window_frames_) * 1000.0 / window;
    s_.mbps = static_cast<double>(window_bytes_) * 8.0 / 1000.0 / window;  // bits/ms / 1000 = Mbit/s
    window_start_ = arrival_ms;
    window_frames_ = window_bytes_ = 0;
  }
  s_.last_media_ms = media_ms;
  prev_arrival_ = arrival_ms;
  have_prev_ = true;
}

FrameStreamStats FrameProbe::StatsAt(double now_ms) const {
  FrameStreamStats s = s_;
  if (!have_prev_ || now_ms - prev_arrival_ > 2000.0)
    s.fps = s.mbps = 0;
  return s;
}

int ConnectsAllowed(double elapsed_s, int started, int in_flight, double per_second, int max_in_flight) {
  long long by_rate = INT_MAX;
  if (per_second > 0)
    by_rate = static_cast<long long>(std::floor(elapsed_s * per_second)) + 1 - started;
  long long by_concurrency = max_in_flight > 0 ? max_in_flight - in_flight : INT_MAX;
  return static_cast<int>(std::max(0LL, std::min(by_rate, by_concurrency)));
}

std::string FormatOnvifClock(uint64_t epoch_ms) {
  const time_t seconds = static_cast<time_t>(epoch_ms / 1000);
  std::tm tm{};
  if (gmtime_s(&tm, &seconds) != 0)
    return {};
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%04d%02d%02dT%02d%02d%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min,
                tm.tm_sec, static_cast<int>(epoch_ms % 1000));
  return buf;
}

}  // namespace tester
