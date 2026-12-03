#pragma once
// Timeline + transport controls under the Frame Preview picture, driving tester::ArchivePlayer.
//
// The player decodes on its own thread; this view pulls frames when they are due on the playback
// clock (frame timestamps x speed), uploads only the frame to show, and draws metadata boxes.

#include <d3d11.h>

#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>

#include "imgui.h"
#include "tester/archive_player.h"
#include "tester/gpu_yuv_converter.h"

class PlaybackView {
 public:
  PlaybackView() = default;
  ~PlaybackView();

  // Called every frame by the Archive Reader panel with its current configuration.
  void Sync(const tester::ReaderConfig& cfg, bool hw_decode, ID3D11Device* device);
  void RefreshTimeline();
  void Shutdown();  // stops the player thread (before ArchiveManager is destroyed)

  // Pulls due frames from the player and uploads the one to show. Once per UI frame.
  void Update(ID3D11Device* device, ID3D11DeviceContext* context);

  // The Frame Preview shows the player picture while active; a table peek deactivates it.
  bool Active() const { return active_ && converter_.Valid(); }
  void Deactivate();
  bool Configured() const { return player_ != nullptr; }

  void DrawPicture(ImVec2 size, bool fit);  // picture + metadata overlay
  void DrawControls();                       // transport, timeline, stats
  float ControlsHeight() const;
  std::string PictureInfo() const;

  // Shared position with the Archive Reader panel. SetCursor: a record shown from an API result moves
  // the timeline marker there, and Play / Reverse / Step start from it. CursorVersion changes whenever
  // the position changes (timeline click / drag / step / playback / SetCursor).
  void SetCursor(uint64_t ms);
  uint64_t CursorMs() const { return shown_ms_; }
  uint64_t CursorVersion() const { return cursor_version_; }

  // Timeline click: show the frame at `ms` (also used by the self test).
  void RequestPeek(uint64_t ms);
  void RequestScrub(uint64_t ms);  // while dragging: I-frame preview, one request in flight
  // BLAZE_TESTER_SELFTEST=peek: clicks the timeline at a few positions through the normal UI path and
  // writes click -> shown latency to `out`. Returns true when finished.
  bool SelfTestStep(const std::string& out_path);
  void SelfTestInject();  // queues the simulated mouse input (called before ImGui::NewFrame)
  // Per UI frame: interval since the previous frame (incl. Present/vsync), CPU time of App::Frame, per-panel times.
  void SelfTestFrame(double interval_ms, double cpu_ms, const std::string& breakdown);

 private:
  enum class Mode { Paused, Forward, Reverse };
  using Clock = std::chrono::steady_clock;

  void Present(const tester::YuvFramePtr& f, ID3D11Device* device, ID3D11DeviceContext* context);
  void StartPlay(Mode m);
  void Pause();
  void Step(bool forward);
  void Reanchor(double media_ms);
  double MediaNow() const;
  double Speed() const;
  void DrawTimeline();
  void DrawStats();
  void SelfTestStats(const char* phase);

  std::unique_ptr<tester::ArchivePlayer> player_;
  std::string config_key_;
  tester::GpuYuvConverter converter_;

  bool active_ = false;
  Mode mode_ = Mode::Paused;
  int speed_index_ = 3;  // 1x
  uint64_t shown_ms_ = 0;
  uint64_t cursor_version_ = 0;
  int shown_w_ = 0, shown_h_ = 0;
  bool shown_hw_ = false;
  bool shown_p010_ = false;

  double anchor_media_ms_ = 0;
  Clock::time_point anchor_wall_{};

  // timeline drag
  bool dragging_ = false;
  uint64_t drag_ms_ = 0;
  uint64_t scrub_sent_ms_ = 0;
  bool scrub_pending_ = false;

  // metadata overlay
  bool show_boxes_ = true;
  std::deque<tester::MetaFrame> meta_;

  // stats
  uint64_t presented_ = 0;
  uint64_t skipped_presents_ = 0;  // decoded but not shown (UI refresh slower than the stream)
  double fps_ = 0, effective_speed_ = 0;
  Clock::time_point stat_wall_{};
  uint64_t stat_presented_ = 0;
  uint64_t stat_media_ = 0;
  bool show_stats_ = false;

  // click -> shown latency of the last peek
  bool peek_pending_ = false;
  uint64_t peek_target_ = 0;
  Clock::time_point peek_requested_{};
  double last_peek_ui_ms_ = -1;
  tester::PlayerStats::SeekTiming last_peek_player_{};

  // self test
  int selftest_state_ = 0;
  int selftest_index_ = 0;
  Clock::time_point selftest_wait_{};
  std::string selftest_report_;
  ImVec2 tl_min_{}, tl_max_{};
  bool timeline_active_ = false;
  bool inj_pos_ = false;
  ImVec2 inj_pos_xy_{};
  int inj_button_ = 0;  // 1 press, 2 release
  int drag_frames_ = 0;
  uint64_t selftest_gap_start_ = 0;
  uint64_t selftest_presented_start_ = 0, selftest_skipped_start_ = 0;
  uint64_t drag_presented_ = 0;
  Clock::time_point drag_mark_{};
  int frames_ = 0, slow_frames_ = 0;
  double max_interval_ = 0, sum_interval_ = 0;
  std::string slowest_;
};
