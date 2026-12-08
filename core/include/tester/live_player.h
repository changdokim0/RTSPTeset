#pragma once
// Decodes a LiveFeed on its own thread for the Frame Preview live view.
//
// - One persistent StreamDecoder, fed the pictures in order: every picture is decoded once (no
//   re-decoding from the key frame per shown picture). Low-delay threading: a picture comes out right
//   after its data.
// - HW decoding runs on a D3D11 device of its own (CreateDecodeDevice), not on the UI's.
// - Decoded pictures wait in a small queue; the UI takes them and paces them by media time.

#include <d3d11.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "tester/live_feed.h"
#include "tester/stream_decoder.h"

namespace tester {

class LivePlayer {
 public:
  static constexpr size_t kOutputQueue = 30;  // decoded pictures the UI has not taken yet

  LivePlayer();
  ~LivePlayer();
  LivePlayer(const LivePlayer&) = delete;
  LivePlayer& operator=(const LivePlayer&) = delete;

  // Takes effect at the next key picture. `ui_device` selects the adapter for HW decoding.
  void SetMode(DecodeMode mode, ID3D11Device* ui_device);
  // Starts decoding `feed` (nullptr: stop). The previous feed is closed; queued pictures are dropped.
  void Attach(std::shared_ptr<LiveFeed> feed);

  struct Picture {
    YuvFramePtr frame;
    std::chrono::steady_clock::time_point arrival{};  // first data of the picture (receive thread)
  };
  std::optional<Picture> Take();  // oldest decoded picture of the current feed

  struct Stats {
    uint64_t decoded = 0;
    uint64_t decode_errors = 0;
    uint64_t output_dropped = 0;  // decoded, but the UI did not take them in time
    double avg_decode_ms = 0;     // per picture, including the copy out of the decoder
    bool hardware = false;
    std::string fallback;  // why HW was not used
    std::string status;    // last error
    LiveFeed::Counters feed;
  };
  Stats GetStats() const;

 private:
  void Run();
  void Decode(const LiveFrame& f, uint64_t generation);

  mutable std::mutex mtx_;  // guards the members up to `thread_`
  std::condition_variable cv_;
  bool quit_ = false;
  std::shared_ptr<LiveFeed> feed_;
  uint64_t generation_ = 0;  // changes with every Attach()
  bool mode_changed_ = false;
  DecodeMode mode_ = DecodeMode::Software;
  ID3D11Device* ui_device_ = nullptr;
  std::deque<Picture> out_;
  Stats stats_;

  // ---- worker-thread state ----
  StreamDecoder decoder_;
  ID3D11Device* own_device_ = nullptr;
  ID3D11Device* own_device_for_ = nullptr;  // the UI device it was created for
  bool need_begin_ = true;                  // restart the decoder at the next key picture

  std::thread thread_;  // last: started after every member is constructed
};

}  // namespace tester
