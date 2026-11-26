#include "tester/rtsp_session.h"

#include <chrono>

#include "RTSPClient.h"
#include "blaze_logger.h"

namespace tester {

const char* RtspTransportName(RtspTransport t) {
  switch (t) {
    case RtspTransport::Udp: return "UDP";
    case RtspTransport::Multicast: return "Multicast";
    default: return "TCP";
  }
}

const char* SessionStateName(SessionState s) {
  switch (s) {
    case SessionState::Waiting: return "Waiting";
    case SessionState::Connecting: return "Connecting";
    case SessionState::Playing: return "Playing";
    case SessionState::Reconnecting: return "Reconnecting";
    case SessionState::Failed: return "Failed";
    case SessionState::Closed: return "Closed";
    default: return "Idle";
  }
}

struct RtspSession::Callbacks {
  static void Frame(void* arg, RTP_FRAME_TYPE type, int64_t timestamp, uint8_t* buf, int len, int frame_number) {
    auto* s = static_cast<RtspSession*>(arg);
    if (s->closing_)
      return;
    const double now = s->NowMs();
    const size_t size = len > 0 ? static_cast<size_t>(len) : 0;
    std::lock_guard<std::mutex> lock(s->mtx_);
    if (type == FRAME_TYPE_VIDEO) {
      s->video_.Add(now, timestamp, size, IsKeyFrame(s->stats_.video_codec, buf, size));
      if (s->first_video_ms_ < 0) {
        s->first_video_ms_ = now;
        s->stats_.first_frame_ms = now - s->connect_start_ms_;
      }
      s->last_video_ms_ = now;
      ++s->video_frames_this_connection_;
      if (frame_number != 0)
        s->stats_.replay_frame_number = frame_number;
    } else if (type == FRAME_TYPE_AUDIO) {
      s->audio_.Add(now, timestamp, size, false);
    }
  }

  static void Rtp(void* arg, const char* track, char* buf, int len) {
    auto* s = static_cast<RtspSession*>(arg);
    if (s->closing_ || len <= 0)
      return;
    auto h = ParseRtpHeader(reinterpret_cast<const uint8_t*>(buf), static_cast<size_t>(len));
    if (!h)
      return;
    std::lock_guard<std::mutex> lock(s->mtx_);
    s->tracks_[track ? track : ""].Add(h->sequence);
  }

  static void Close(void* arg, int err, int result) {
    auto* s = static_cast<RtspSession*>(arg);
    if (s->closing_)
      return;  // our own TEARDOWN
    std::lock_guard<std::mutex> lock(s->mtx_);
    if (s->disconnected_)
      return;
    s->disconnected_ = true;
    s->disconnect_ms_ = s->NowMs();
    ++s->stats_.disconnects;
    s->stats_.state = SessionState::Failed;
    s->stats_.error = "closed by peer (err=" + std::to_string(err) + ", result=" + std::to_string(result) + ")";
  }
};

RtspSession::RtspSession(RtspSessionConfig config) : cfg_(std::move(config)) {
  epoch_ms_ = NowMs();
  stats_.id = cfg_.id;
  stats_.label = cfg_.label;
  stats_.display_url = cfg_.display_url;
}

RtspSession::~RtspSession() { Close(); }

double RtspSession::NowMs() const {
  using namespace std::chrono;
  return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count() - epoch_ms_;
}

double RtspSession::MsSinceDisconnect() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return disconnect_ms_ < 0 ? 0 : NowMs() - disconnect_ms_;
}

void RtspSession::SetState(SessionState s, const std::string& error) {
  std::lock_guard<std::mutex> lock(mtx_);
  stats_.state = s;
  if (!error.empty())
    stats_.error = error;
}

SessionState RtspSession::State() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return stats_.state;
}

bool RtspSession::Connect() {
  Close();  // a reconnect replaces the previous connection
  const bool reconnect = disconnected_.load();
  {
    std::lock_guard<std::mutex> lock(mtx_);
    connect_start_ms_ = NowMs();
    first_video_ms_ = last_video_ms_ = -1;
    video_frames_this_connection_ = 0;
    stats_.state = reconnect ? SessionState::Reconnecting : SessionState::Connecting;
    // A new connection restarts the RTP sequence numbering; the counters keep their totals.
    for (auto& [track, t] : tracks_)
      t.Rebase();
    video_.Rebase();
    audio_.Rebase();
  }
  closing_ = false;
  auto client = std::make_unique<RTSPClient>();
  const auto& pb = cfg_.playback;
  // The library takes (url, streamType, timeout, rtpOnly, isPlayback).
  if (client->openURL(cfg_.url.c_str(), static_cast<int>(cfg_.transport), cfg_.timeout_sec, false, pb.enabled) != 0) {
    SetState(SessionState::Failed, "openURL failed (DESCRIBE / SETUP)");
    BLAZE_LOG_WARN("[RTSP] session {} openURL failed: {}", cfg_.id, cfg_.display_url);
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(mtx_);
    stats_.video_codec = client->videoCodec() ? client->videoCodec() : "";
    stats_.audio_codec = client->audioCodec() ? client->audioCodec() : "";
    stats_.width = client->videoWidth();
    stats_.height = client->videoHeight();
  }
  int rc;
  if (pb.enabled) {
    rc = client->playURL2(&Callbacks::Frame, this, &Callbacks::Close, this, &Callbacks::Rtp, this, nullptr, nullptr, FormatOnvifClock(pb.start_ms),
                          pb.end_ms ? FormatOnvifClock(pb.end_ms) : std::string(), pb.scale);
  } else {
    rc = client->playURL(&Callbacks::Frame, this, &Callbacks::Close, this, &Callbacks::Rtp, this);
  }
  if (rc != 0) {
    closing_ = true;
    client->closeURL();
    SetState(SessionState::Failed, pb.enabled ? "PLAY (playback range) failed" : "PLAY failed");
    BLAZE_LOG_WARN("[RTSP] session {} PLAY failed: {}", cfg_.id, cfg_.display_url);
    return false;
  }
  client_ = std::move(client);
  std::lock_guard<std::mutex> lock(mtx_);
  const double now = NowMs();
  stats_.connect_ms = now - connect_start_ms_;
  ++stats_.connects;
  if (reconnect && disconnect_ms_ >= 0)
    stats_.last_recovery_ms = now - disconnect_ms_;
  disconnected_ = false;
  stats_.state = SessionState::Playing;
  stats_.error.clear();
  return true;
}

void RtspSession::Close() {
  if (!client_)
    return;
  closing_ = true;  // callbacks during TEARDOWN are ignored
  client_->closeURL();
  client_.reset();
}

RtspSessionStats RtspSession::Snapshot() const {
  std::lock_guard<std::mutex> lock(mtx_);
  RtspSessionStats s = stats_;
  const double now = NowMs();
  s.video = video_.StatsAt(now);
  s.audio = audio_.StatsAt(now);
  for (const auto& [track, t] : tracks_) {
    s.rtp_packets += t.received;
    s.rtp_lost += t.lost;
    s.rtp_reordered += t.reordered;
    s.rtp_duplicates += t.duplicates;
    s.rtp_resyncs += t.resyncs;
  }
  s.rtp_loss_rate = s.rtp_packets + s.rtp_lost ? static_cast<double>(s.rtp_lost) / static_cast<double>(s.rtp_packets + s.rtp_lost) : 0.0;
  if (last_video_ms_ >= 0)
    s.idle_ms = now - last_video_ms_;
  if (video_frames_this_connection_ > 1 && last_video_ms_ > first_video_ms_)
    s.avg_fps = static_cast<double>(video_frames_this_connection_ - 1) * 1000.0 / (last_video_ms_ - first_video_ms_);
  return s;
}

}  // namespace tester
