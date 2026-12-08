#pragma once
// One RTSP session on top of the RTSP/ client library (used as-is): connect (OPTIONS / DESCRIBE /
// SETUP / PLAY), measure everything it receives, close. Usable on its own for single-session
// feature tests; RtspLoadTest runs many of them.
//
// Threading: Connect() / Close() block and must not run concurrently with each other (the caller
// serializes them per session). Frame / packet / close callbacks arrive on the library's receive
// thread. Snapshot() may be called from any thread.

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "tester/live_feed.h"
#include "tester/rtsp_probe.h"

class RTSPClient;

namespace tester {

// Values are the library's openURL(streamType) argument.
enum class RtspTransport { Udp = 0, Tcp = 1, Multicast = 2 };
const char* RtspTransportName(RtspTransport t);

struct RtspPlayback {
  bool enabled = false;  // false: live (PLAY without Range)
  uint64_t start_ms = 0;  // epoch ms, sent as ONVIF "Range: clock=<start>-[<end>]"
  uint64_t end_ms = 0;    // 0: open ended
  float scale = 1.0f;
};

struct RtspSessionConfig {
  int id = 0;
  std::string label;        // e.g. "3 / primary"
  std::string url;          // may contain credentials - never shown in UI
  std::string display_url;  // masked
  int timeout_sec = 5;
  RtspTransport transport = RtspTransport::Tcp;
  RtspPlayback playback;
};

enum class SessionState { Idle, Waiting, Connecting, Playing, Reconnecting, Failed, Closed };
const char* SessionStateName(SessionState s);

struct RtspSessionStats {
  int id = 0;
  std::string label;
  std::string display_url;
  SessionState state = SessionState::Idle;
  std::string error;
  std::string video_codec, audio_codec;
  int width = 0, height = 0;

  FrameStreamStats video, audio;
  // RTP over all tracks
  uint64_t rtp_packets = 0, rtp_lost = 0, rtp_reordered = 0, rtp_duplicates = 0, rtp_resyncs = 0;
  double rtp_loss_rate = 0;

  double connect_ms = 0;      // last successful connect (openURL + play)
  double first_frame_ms = 0;  // connect start -> first video frame
  double idle_ms = 0;         // since the last video frame
  double avg_fps = 0;         // video frames / time since the first frame (current connection)
  int64_t replay_frame_number = 0;  // vendor RTP extension (playback streams), 0 when absent
  uint64_t connects = 0;      // successful connects
  uint64_t disconnects = 0;   // closed by the peer / network
  double last_recovery_ms = 0;  // disconnect -> playing again (reconnect)
};

class RtspSession {
 public:
  explicit RtspSession(RtspSessionConfig config);
  ~RtspSession();
  RtspSession(const RtspSession&) = delete;
  RtspSession& operator=(const RtspSession&) = delete;

  const RtspSessionConfig& Config() const { return cfg_; }

  bool Connect();  // blocking (up to timeout_sec per step); replaces an earlier connection
  void Close();    // TEARDOWN; no callbacks after it returns

  // The peer / network ended a connection that Connect() established (not Close()).
  bool Disconnected() const { return disconnected_; }
  double MsSinceDisconnect() const;

  void SetState(SessionState s, const std::string& error = {});
  SessionState State() const;
  RtspSessionStats Snapshot() const;

  // Whole pictures of this session go to `feed` (nullptr: none) until it is closed or replaced.
  void SetLiveFeed(std::shared_ptr<LiveFeed> feed);

 private:
  struct Callbacks;  // library callback trampolines (rtsp_session.cpp), keeps the library headers private
  friend struct Callbacks;
  double NowMs() const;

  RtspSessionConfig cfg_;
  std::unique_ptr<RTSPClient> client_;  // touched only by Connect / Close
  std::atomic<bool> closing_{false};
  std::atomic<bool> disconnected_{false};

  mutable std::mutex mtx_;  // guards everything below
  RtspSessionStats stats_;
  FrameProbe video_, audio_;
  std::map<std::string, RtpSequenceTracker> tracks_;
  double epoch_ms_ = 0;          // NowMs() origin
  double connect_start_ms_ = 0;
  double first_video_ms_ = -1, last_video_ms_ = -1;
  uint64_t video_frames_this_connection_ = 0;
  double disconnect_ms_ = -1;
  PictureSplitter splitter_;  // video callbacks -> pictures
  std::vector<uint8_t> extradata_;

  // Live feed (only the session shown in the preview has one). The library calls the RTP callback
  // of a packet before the frame callbacks of its NAL units, so the marker bit ends a picture at once.
  std::shared_ptr<LiveFeed> live_feed_;
  LiveFrameAssembler assembler_;
  bool rtp_marker_ = false;       // last RTP packet
  bool rtp_aggregate_ = false;    // last RTP packet holds several NAL units
  bool end_after_packet_ = false;  // the marker was on an aggregation packet: end at the next packet
};

}  // namespace tester
