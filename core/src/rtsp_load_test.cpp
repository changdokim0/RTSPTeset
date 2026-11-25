#include "tester/rtsp_load_test.h"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <sstream>
#include <stop_token>
#include <thread>

#include "RTSPClient.h"
#include "blaze_logger.h"

namespace tester {

using Clock = std::chrono::steady_clock;

namespace {
double MsBetween(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); }
}  // namespace

const char* SessionStateName(SessionState s) {
  switch (s) {
    case SessionState::Connecting: return "Connecting";
    case SessionState::Playing: return "Playing";
    case SessionState::Failed: return "Failed";
    case SessionState::Closed: return "Closed";
    default: return "Idle";
  }
}

struct RtspLoadTest::Session {
  explicit Session(RtspSessionConfig c) : cfg(std::move(c)) {
    stats.id = cfg.id;
    stats.label = cfg.label;
    stats.display_url = cfg.display_url;
  }

  RtspSessionConfig cfg;
  mutable std::mutex mtx;  // guards everything below
  std::condition_variable_any cv;
  RtspSessionStats stats;
  bool stopping = false;
  bool have_frame_number = false;
  Clock::time_point start_time{};
  Clock::time_point first_frame_time{};
  Clock::time_point last_frame_time{};
  Clock::time_point window_start{};
  uint64_t window_frames = 0;
  std::jthread thread;  // declared last: joined before the members above are destroyed

  static void OnFrame(void* arg, RTP_FRAME_TYPE type, int64_t timestamp, uint8_t* /*buf*/, int len, int frame_number) {
    static_cast<Session*>(arg)->HandleFrame(type, timestamp, len, frame_number);
  }
  static void OnClose(void* arg, int err, int result) { static_cast<Session*>(arg)->HandleClose(err, result); }

  void HandleFrame(RTP_FRAME_TYPE type, int64_t timestamp, int len, int frame_number) {
    if (type != FRAME_TYPE_VIDEO)
      return;
    const auto now = Clock::now();
    std::lock_guard<std::mutex> lock(mtx);
    if (stats.frames == 0) {
      first_frame_time = now;
      window_start = now;
      stats.first_frame_ms = MsBetween(start_time, now);
    }
    ++stats.frames;
    stats.bytes += len > 0 ? static_cast<uint64_t>(len) : 0;
    stats.last_timestamp = timestamp;
    last_frame_time = now;

    if (have_frame_number) {
      const int64_t expected = stats.last_frame_number + 1;
      if (frame_number > expected)
        stats.drops += static_cast<uint64_t>(frame_number - expected);
      else if (frame_number < expected)
        ++stats.reorders;
    }
    have_frame_number = true;
    stats.last_frame_number = frame_number;

    ++window_frames;
    const double window_ms = MsBetween(window_start, now);
    if (window_ms >= 1000.0) {
      stats.fps = window_frames * 1000.0 / window_ms;
      window_frames = 0;
      window_start = now;
    }
    const double total_ms = MsBetween(first_frame_time, now);
    if (stats.frames > 1 && total_ms > 0)
      stats.avg_fps = (stats.frames - 1) * 1000.0 / total_ms;
  }

  void HandleClose(int err, int result) {
    std::lock_guard<std::mutex> lock(mtx);
    if (stopping)
      return;
    stats.state = SessionState::Failed;
    stats.error = "closed by peer (err=" + std::to_string(err) + ", result=" + std::to_string(result) + ")";
  }

  void SetState(SessionState s, std::string error = {}) {
    std::lock_guard<std::mutex> lock(mtx);
    stats.state = s;
    if (!error.empty())
      stats.error = std::move(error);
  }

  void Run(std::stop_token st) {
    {
      std::lock_guard<std::mutex> lock(mtx);
      start_time = Clock::now();
      stats.state = SessionState::Connecting;
    }
    auto client = std::make_unique<RTSPClient>();
    const auto t0 = Clock::now();
    if (client->openURL(cfg.url.c_str(), 1, cfg.timeout_sec) != 0) {
      SetState(SessionState::Failed, "openURL failed");
      BLAZE_LOG_WARN("[RTSP] session {} openURL failed: {}", cfg.id, cfg.display_url);
      return;
    }
    if (st.stop_requested()) {
      client->closeURL();
      SetState(SessionState::Closed);
      return;
    }
    if (client->playURL(&Session::OnFrame, this, &Session::OnClose, this) != 0) {
      client->closeURL();
      SetState(SessionState::Failed, "playURL failed");
      BLAZE_LOG_WARN("[RTSP] session {} playURL failed: {}", cfg.id, cfg.display_url);
      return;
    }
    {
      std::unique_lock<std::mutex> lock(mtx);
      stats.connect_ms = MsBetween(t0, Clock::now());
      stats.width = client->videoWidth();
      stats.height = client->videoHeight();
      if (stats.state == SessionState::Connecting)
        stats.state = SessionState::Playing;
      // Sleep until Stop() is requested.
      cv.wait(lock, st, [] { return false; });
      stopping = true;
    }
    client->closeURL();  // same thread that opened it
    client.reset();
    std::lock_guard<std::mutex> lock(mtx);
    if (stats.state != SessionState::Failed)
      stats.state = SessionState::Closed;
  }

  RtspSessionStats Snapshot() const {
    std::lock_guard<std::mutex> lock(mtx);
    RtspSessionStats s = stats;
    if (stats.frames > 0)
      s.idle_ms = MsBetween(last_frame_time, Clock::now());
    if (s.idle_ms > 2000.0)
      s.fps = 0.0;
    return s;
  }
};

RtspLoadTest::RtspLoadTest() = default;

RtspLoadTest::~RtspLoadTest() { Stop(); }

void RtspLoadTest::Start(const std::vector<RtspSessionConfig>& sessions) {
  Stop();
  sessions_.reserve(sessions.size());
  for (const auto& cfg : sessions) {
    auto s = std::make_unique<Session>(cfg);
    Session* raw = s.get();
    s->thread = std::jthread([raw](std::stop_token st) { raw->Run(st); });
    sessions_.push_back(std::move(s));
  }
  BLAZE_LOG_INFO("[RTSP] started {} session(s)", sessions.size());
}

void RtspLoadTest::Stop() {
  if (sessions_.empty())
    return;
  for (auto& s : sessions_)
    s->thread.request_stop();  // all sessions close in parallel
  for (auto& s : sessions_) {
    if (s->thread.joinable())
      s->thread.join();
  }
  BLAZE_LOG_INFO("[RTSP] stopped {} session(s)", sessions_.size());
  sessions_.clear();
}

std::vector<RtspSessionStats> RtspLoadTest::Snapshot() const {
  std::vector<RtspSessionStats> out;
  out.reserve(sessions_.size());
  for (const auto& s : sessions_)
    out.push_back(s->Snapshot());
  return out;
}

std::string ExpandTemplate(const std::string& tmpl, const std::map<std::string, std::string>& vars) {
  std::string out;
  out.reserve(tmpl.size() + 32);
  for (size_t i = 0; i < tmpl.size();) {
    if (tmpl[i] == '{') {
      size_t close = tmpl.find('}', i + 1);
      if (close != std::string::npos) {
        auto it = vars.find(tmpl.substr(i + 1, close - i - 1));
        if (it != vars.end()) {
          out += it->second;
          i = close + 1;
          continue;
        }
      }
    }
    out.push_back(tmpl[i++]);
  }
  return out;
}

std::string MaskCredentials(const std::string& url) {
  size_t scheme = url.find("://");
  size_t start = scheme == std::string::npos ? 0 : scheme + 3;
  size_t at = url.find('@', start);
  size_t slash = url.find('/', start);
  if (at == std::string::npos || (slash != std::string::npos && slash < at))
    return url;
  size_t colon = url.find(':', start);
  if (colon == std::string::npos || colon > at)
    return url;
  return url.substr(0, colon + 1) + "***" + url.substr(at);
}

std::vector<std::pair<std::string, std::string>> ParseHostCsv(std::istream& in) {
  std::vector<std::pair<std::string, std::string>> out;
  std::string line;
  auto trim = [](std::string s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    size_t e = s.find_last_not_of(" \t\r\n");
    return b == std::string::npos ? std::string() : s.substr(b, e - b + 1);
  };
  while (std::getline(in, line)) {
    line = trim(line);
    if (line.empty() || line[0] == '#')
      continue;
    std::istringstream ss(line);
    std::string ip, port;
    if (std::getline(ss, ip, ',') && std::getline(ss, port, ',')) {
      ip = trim(ip);
      port = trim(port);
      if (!ip.empty() && !port.empty())
        out.emplace_back(ip, port);
    } else if (!ip.empty()) {
      out.emplace_back(trim(ip), "554");
    }
  }
  return out;
}

}  // namespace tester
