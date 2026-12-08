#pragma once
// Live picture of one RTSP session, shown in the Frame Preview.
//
// tester::LivePlayer decodes the session's pictures on its own thread (each picture once). This view
// shows them on a clock driven by the stream's media timestamps, kBufferMs behind the newest picture,
// so network / decode jitter is absorbed instead of showing as stutter:
// - a picture is shown when the clock reaches its timestamp (at most one per UI frame);
// - when no picture is there in time (stall), the clock waits at the shown picture rather than
//   rushing through the late ones afterwards;
// - latency that built up (stall, slower clock) is caught up by running the clock slightly faster;
// - a timestamp jump (reconnect, RTP timestamp wrap) restarts the clock.

#include <d3d11.h>

#include <chrono>
#include <deque>
#include <memory>
#include <string>

#include "imgui.h"
#include "tester/gpu_yuv_converter.h"
#include "tester/live_player.h"

class LiveView {
 public:
  static constexpr double kBufferMs = 100;  // shown this far behind the newest picture
  static constexpr double kCatchUpRate = 1.05;
  static constexpr double kJumpMs = 3000;      // farther than this from the clock: discontinuity
  static constexpr double kMaxBehindMs = 2000;  // more latency than this is dropped at once

  LiveView() = default;
  ~LiveView();

  void Start(std::shared_ptr<tester::LiveFeed> feed, std::string label);
  void Stop();  // the feed is closed (its session stops feeding it); the view becomes inactive
  bool Active() const { return active_ && converter_.Valid(); }
  bool Running() const { return active_; }

  // Once per UI frame: takes decoded pictures and shows the one that is due.
  void Update(ID3D11Device* device, ID3D11DeviceContext* context, bool hw_decode);
  void DrawPicture(ImVec2 size, bool fit);
  // Two lines of fixed height that do not wrap, so the picture below never moves: what is shown
  // (label, size, pipeline), then the stats with every value in a slot of fixed width.
  void DrawInfo() const;
  const std::string& Label() const { return label_; }

 private:
  using Clock = std::chrono::steady_clock;
  void Present(const tester::LivePlayer::Picture& p, ID3D11Device* device, ID3D11DeviceContext* context);

  std::unique_ptr<tester::LivePlayer> player_;  // created at the first Start()
  std::shared_ptr<tester::LiveFeed> feed_;
  std::string label_;
  bool active_ = false;
  tester::GpuYuvConverter converter_;

  std::deque<tester::LivePlayer::Picture> pending_;  // decoded, not shown yet (oldest first)
  bool clock_started_ = false;
  double clock_ms_ = 0;  // media time on screen
  double rate_ = 1.0;
  Clock::time_point last_update_{};
  double shown_ms_ = 0;
  bool have_shown_ = false;
  bool stalled_ = false;

  // shown picture / stats
  int shown_w_ = 0, shown_h_ = 0;
  bool shown_hw_ = false, shown_p010_ = false;
  double depth_ms_ = 0;  // buffered ahead of the clock (drives the catch-up rate)
  uint64_t presented_ = 0, skipped_ = 0, stalls_ = 0;
  // Displayed values: averages over the last stat period, so the text changes every kStatSec
  // instead of every UI frame.
  static constexpr double kStatSec = 2.0;
  Clock::time_point stat_wall_{};
  uint64_t stat_presented_ = 0;
  double latency_sum_ = 0, depth_sum_ = 0;  // receive -> on screen per shown picture; depth per update
  uint64_t latency_n_ = 0, depth_n_ = 0;
  double shown_fps_ = 0, shown_latency_ms_ = 0, shown_depth_ms_ = 0;
  tester::LivePlayer::Stats player_stats_;
};
