#pragma once
// Live pictures of one RTSP session, for the Frame Preview live view.
//
//   receive thread:  LiveFrameAssembler joins the library's per-NAL callbacks into whole pictures
//                    and pushes them into a LiveFeed (never blocks the receive thread).
//   decoder thread:  LivePlayer pops them in order and decodes each picture once.
//
// Pure (no sockets, no decoder): unit tested.

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "Pnx++/Media/MediaDefine.h"

namespace tester {

// SDP codec name ("H264", "H265", "JPEG", ...) -> decoder codec type.
Pnx::Media::VideoCodecType VideoCodecFromName(const std::string& name);

struct LiveFrame {
  int64_t media_ms = 0;
  bool key = false;
  std::chrono::steady_clock::time_point arrival{};  // first data of the picture
  Pnx::Media::VideoCodecType codec = Pnx::Media::VideoCodecType::Unknown;
  std::vector<uint8_t> data;  // Annex-B; a key picture starts with the SDP parameter sets
};

class LiveFrameAssembler {
 public:
  // New connection: `extradata` are the SDP parameter sets (Annex-B), put in front of every key
  // picture so that decoding can start even if the server never sends them in band.
  void Reset(Pnx::Media::VideoCodecType codec, std::vector<uint8_t> extradata);
  // One callback's data. `starts_picture` (PictureSplitter): the pending picture is complete and returned.
  std::optional<LiveFrame> Add(const uint8_t* data, size_t size, int64_t media_ms, bool key, bool starts_picture,
                               std::chrono::steady_clock::time_point arrival);
  // The RTP packet of the last data had the marker bit: the pending picture is complete.
  std::optional<LiveFrame> End();

 private:
  Pnx::Media::VideoCodecType codec_ = Pnx::Media::VideoCodecType::Unknown;
  std::vector<uint8_t> extradata_;
  std::optional<LiveFrame> cur_;
};

class LiveFeed {
 public:
  // Pictures waiting for the decoder. A decoder that falls this far behind restarts at the next key
  // picture instead of showing an ever older picture.
  static constexpr size_t kCapacity = 30;

  struct Counters {
    uint64_t pushed = 0;
    uint64_t dropped = 0;  // overflow, or waiting for a key picture
  };

  void Push(LiveFrame f);  // receive thread; never blocks for long
  // Decoder thread: the oldest picture, waiting up to `timeout`. nullopt: none, or closed.
  std::optional<LiveFrame> Pop(std::chrono::milliseconds timeout);
  void Close();  // the viewer is gone: Push() does nothing, Pop() returns at once
  bool Closed() const;
  Counters Stats() const;

 private:
  mutable std::mutex mtx_;
  std::condition_variable cv_;
  std::deque<LiveFrame> queue_;
  bool closed_ = false;
  bool wait_key_ = true;  // decoding starts (and restarts after an overflow) at a key picture
  Counters counters_;
};

}  // namespace tester
