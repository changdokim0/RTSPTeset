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

std::optional<size_t> RtpPayloadOffset(const uint8_t* data, size_t size) {
  if (!ParseRtpHeader(data, size))
    return std::nullopt;
  size_t offset = 12 + 4 * static_cast<size_t>(data[0] & 0x0F);  // CSRCs
  if (data[0] & 0x10) {                                           // header extension
    if (offset + 4 > size)
      return std::nullopt;
    offset += 4 + 4 * static_cast<size_t>((data[offset + 2] << 8) | data[offset + 3]);
  }
  if (offset > size)
    return std::nullopt;
  return offset;
}

bool IsAggregationPayload(std::string_view codec, const uint8_t* payload, size_t size) {
  if (!payload || size == 0)
    return false;
  if (codec == "H264") {
    const int type = payload[0] & 0x1F;
    return type >= 24 && type <= 27;  // STAP-A/B, MTAP16/24
  }
  if (codec == "H265")
    return ((payload[0] >> 1) & 0x3F) == 48;  // AP
  return false;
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

bool IsParameterSetsOnly(std::string_view codec, const uint8_t* data, size_t size) {
  if (!data || size == 0)
    return false;
  if (codec == "H264")
    return !ForEachNal(data, size, [](const uint8_t* nal, size_t) {
      const int type = nal[0] & 0x1F;
      return type != 7 && type != 8;
    });
  if (codec == "H265")
    return !ForEachNal(data, size, [](const uint8_t* nal, size_t) {
      const int type = (nal[0] >> 1) & 0x3F;
      return type < 32 || type > 34;
    });
  return false;
}

namespace {

struct SliceScan {
  bool slice = false;        // holds a slice of a picture (VCL NAL unit)
  bool first_slice = false;  // its first slice starts a picture
};

SliceScan ScanSlices(std::string_view codec, const uint8_t* data, size_t size) {
  SliceScan r;
  if (codec == "H264") {
    ForEachNal(data, size, [&](const uint8_t* nal, size_t n) {
      const int type = nal[0] & 0x1F;
      if (type >= 1 && type <= 5) {
        if (!r.slice)
          r.first_slice = n >= 2 && (nal[1] & 0x80) != 0;  // first_mb_in_slice ue(v) == 0 is the bit '1'
        r.slice = true;
      }
      return false;
    });
  } else if (codec == "H265") {
    ForEachNal(data, size, [&](const uint8_t* nal, size_t n) {
      const int type = (nal[0] >> 1) & 0x3F;
      if (type <= 31) {
        if (!r.slice)
          r.first_slice = n >= 3 && (nal[2] & 0x80) != 0;  // first_slice_segment_in_pic_flag
        r.slice = true;
      }
      return false;
    });
  }
  return r;
}

}  // namespace

bool PictureSplitter::StartsPicture(std::string_view codec, int64_t media_ms, const uint8_t* data, size_t size) {
  if (codec != "H264" && codec != "H265") {
    open_ = true;
    media_ms_ = media_ms;
    return true;
  }
  const SliceScan s = ScanSlices(codec, data, size);
  if (!open_ || media_ms != media_ms_) {
    open_ = true;
    media_ms_ = media_ms;
    has_slice_ = s.slice;
    return true;
  }
  if (s.slice && s.first_slice && has_slice_)
    return true;  // same timestamp, but the next picture
  has_slice_ = has_slice_ || s.slice;
  return false;
}

void FrameProbe::Rebase() {
  have_prev_ = false;
  last_key_arrival_ = -1;
  frames_since_key_ = 0;
  RestartWindow();
}

void FrameProbe::RestartWindow() {
  pictures_.clear();
  have_aligned_ = false;
}

void FrameProbe::Add(double arrival_ms, int64_t media_ms, size_t bytes, bool key) {
  ++s_.frames;
  s_.bytes += bytes;
  if (have_prev_) {
    const int64_t media_delta = media_ms - s_.last_media_ms;
    if (media_delta < 0)
      ++s_.ts_backwards;
    else if (media_delta > kGapMs)
      ++s_.ts_gaps;
    else {  // jitter only over normal frame intervals
      const double d = (arrival_ms - prev_arrival_) - static_cast<double>(media_delta);
      s_.jitter_ms += (std::abs(d) - s_.jitter_ms) / 16.0;
    }
    // A clock that went back (RTP timestamp wrap, new stream) or jumped further than a window cannot
    // be measured across. A shorter jump stays in the window: those pictures are missing.
    if (media_delta < 0 || media_delta > kMaxRateWindowMs)
      RestartWindow();
  }
  while (!pictures_.empty() && pictures_.front().media_ms < media_ms - kMaxRateWindowMs)
    pictures_.pop_front();
  pictures_.push_back({media_ms, bytes, false});
  cur_arrival_ = arrival_ms;
  s_.last_media_ms = media_ms;
  prev_arrival_ = arrival_ms;
  have_prev_ = true;

  if (key)
    MarkKey(arrival_ms, false);
  else
    ++frames_since_key_;
  // Whole-GOP rates are kept until the next key frame, unless that is too far away.
  if (!have_aligned_ || media_ms - aligned_end_ms_ > kMaxRateWindowMs)
    UpdateSlidingRates();
}

void FrameProbe::AddToFrame(size_t bytes, bool key) {
  if (!have_prev_ || pictures_.empty())
    return;
  s_.bytes += bytes;
  pictures_.back().bytes += bytes;
  if (key && !pictures_.back().key)
    MarkKey(cur_arrival_, true);
}

void FrameProbe::MarkKey(double arrival_ms, bool counted) {
  ++s_.key_frames;
  // `counted`: the picture was already counted in the previous GOP (its key data came later).
  const uint64_t previous_gop = counted && frames_since_key_ > 0 ? frames_since_key_ - 1 : frames_since_key_;
  if (last_key_arrival_ >= 0) {
    s_.key_interval_ms = arrival_ms - last_key_arrival_;
    s_.gop_frames = previous_gop;
  }
  last_key_arrival_ = arrival_ms;
  frames_since_key_ = 1;
  pictures_.back().key = true;
  UpdateAlignedRates();
}

void FrameProbe::SetRates(size_t first, int64_t end_ms) {
  const int64_t span = end_ms - pictures_[first].media_ms;
  if (span <= 0)
    return;
  uint64_t count = 0, bytes = 0;
  for (size_t i = first; i + 1 < pictures_.size(); ++i) {  // the current picture is not complete yet
    ++count;
    bytes += pictures_[i].bytes;
  }
  s_.fps = static_cast<double>(count) * 1000.0 / static_cast<double>(span);
  s_.mbps = static_cast<double>(bytes) * 8.0 / 1000.0 / static_cast<double>(span);  // bits/ms / 1000 = Mbit/s
  s_.rate_window_ms = static_cast<double>(span);
}

void FrameProbe::UpdateAlignedRates() {
  // From the newest earlier key frame that is at least kMinRateWindowMs back, up to this one.
  const int64_t end = pictures_.back().media_ms;
  for (size_t i = pictures_.size() - 1; i-- > 0;) {
    if (!pictures_[i].key || end - pictures_[i].media_ms < kMinRateWindowMs)
      continue;
    if (end - pictures_[i].media_ms > kMaxRateWindowMs)
      return;  // GOP longer than a window: the sliding rates stay
    SetRates(i, end);
    have_aligned_ = true;
    aligned_end_ms_ = end;
    return;
  }
}

void FrameProbe::UpdateSlidingRates() {
  const int64_t end = pictures_.back().media_ms;
  size_t first = 0;
  while (first + 1 < pictures_.size() && pictures_[first].media_ms < end - kMinRateWindowMs)
    ++first;
  if (end - pictures_[first].media_ms >= kFirstRateMs)
    SetRates(first, end);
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
