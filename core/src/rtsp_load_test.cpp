#include "tester/rtsp_load_test.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <sstream>
#include <stop_token>
#include <thread>

#include "blaze_logger.h"

namespace tester {

using Clock = std::chrono::steady_clock;

namespace {
double SecondsSince(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }
constexpr size_t kMaxHistory = 24 * 3600;  // one sample per second
}  // namespace

struct RtspLoadTest::Impl {
  struct Slot {
    std::unique_ptr<RtspSession> session;
    std::atomic<bool> busy{false};  // a connect job is queued / running
    double last_attempt_s = -1e9;   // manager thread only
  };

  RtspLoadOptions options;
  std::vector<std::unique_ptr<Slot>> slots;  // fixed during a run
  Clock::time_point start_time{};
  std::atomic<bool> running{false};
  std::atomic<double> elapsed_at_stop{0};
  std::atomic<int> in_flight{0};
  int started = 0;  // initial connects queued (manager thread only)

  std::mutex queue_mtx;
  std::condition_variable_any queue_cv;
  std::deque<size_t> queue;
  std::vector<std::jthread> workers;
  std::jthread manager;

  mutable std::mutex history_mtx;
  std::vector<RtspLoadSample> history;

  void Enqueue(size_t i, double now_s) {
    slots[i]->busy = true;
    slots[i]->last_attempt_s = now_s;
    ++in_flight;
    {
      std::lock_guard<std::mutex> lock(queue_mtx);
      queue.push_back(i);
    }
    queue_cv.notify_one();
  }

  void Worker(std::stop_token st) {
    while (true) {
      size_t i;
      {
        std::unique_lock<std::mutex> lock(queue_mtx);
        if (!queue_cv.wait(lock, st, [&] { return !queue.empty(); }))
          return;  // stop requested
        i = queue.front();
        queue.pop_front();
      }
      Slot& slot = *slots[i];
      if (!st.stop_requested())
        slot.session->Connect();
      slot.busy = false;
      --in_flight;
    }
  }

  void Manager(std::stop_token st) {
    double next_sample = 1.0;
    std::mutex sleep_mtx;
    std::condition_variable_any sleep_cv;
    while (!st.stop_requested()) {
      const double now = SecondsSince(start_time);
      // Initial connects, paced.
      int allow = ConnectsAllowed(now, started, in_flight, options.connects_per_sec, options.max_concurrent_connects);
      while (allow-- > 0 && started < static_cast<int>(slots.size()))
        Enqueue(static_cast<size_t>(started++), now);
      // Reconnects: failed or dropped sessions, after the delay since their last attempt.
      if (options.reconnect) {
        const double delay = options.reconnect_delay_ms / 1000.0;
        for (size_t i = 0; i < static_cast<size_t>(started); ++i) {
          Slot& slot = *slots[i];
          if (slot.busy || now - slot.last_attempt_s < delay)
            continue;
          if (options.max_concurrent_connects > 0 && in_flight >= options.max_concurrent_connects)
            break;
          if (slot.session->State() != SessionState::Failed)
            continue;
          slot.session->SetState(SessionState::Reconnecting);
          Enqueue(i, now);
        }
      }
      if (now >= next_sample) {
        Sample(now);
        next_sample = std::floor(now) + 1.0;
      }
      std::unique_lock<std::mutex> lock(sleep_mtx);
      sleep_cv.wait_for(lock, st, std::chrono::milliseconds(20), [] { return false; });
    }
  }

  void Sample(double t) {
    RtspLoadSample s;
    s.t_s = t;
    for (const auto& slot : slots) {
      const RtspSessionStats st = slot->session->Snapshot();
      s.video_fps += st.video.fps;
      s.mbps += st.video.mbps + st.audio.mbps;
      s.rtp_lost += st.rtp_lost;
      s.playing += st.state == SessionState::Playing;
      s.connecting += st.state == SessionState::Connecting || st.state == SessionState::Reconnecting;
      s.failed += st.state == SessionState::Failed;
    }
    std::lock_guard<std::mutex> lock(history_mtx);
    if (history.size() >= kMaxHistory)
      history.erase(history.begin());
    history.push_back(s);
  }
};

RtspLoadTest::RtspLoadTest() : impl_(std::make_unique<Impl>()) {}

RtspLoadTest::~RtspLoadTest() { Stop(); }

void RtspLoadTest::Start(const std::vector<RtspSessionConfig>& sessions, const RtspLoadOptions& options) {
  Stop();
  impl_ = std::make_unique<Impl>();  // previous results are dropped here
  Impl& m = *impl_;
  m.options = options;
  m.slots.reserve(sessions.size());
  for (const auto& cfg : sessions) {
    auto slot = std::make_unique<Impl::Slot>();
    slot->session = std::make_unique<RtspSession>(cfg);
    slot->session->SetState(SessionState::Waiting);
    m.slots.push_back(std::move(slot));
  }
  m.start_time = Clock::now();
  m.running = true;
  const int workers = std::max(1, std::min<int>(options.max_concurrent_connects > 0 ? options.max_concurrent_connects : 64,
                                                static_cast<int>(sessions.size())));
  for (int i = 0; i < workers; ++i)
    m.workers.emplace_back([&m](std::stop_token st) { m.Worker(st); });
  m.manager = std::jthread([&m](std::stop_token st) { m.Manager(st); });
  BLAZE_LOG_INFO("[RTSP] started {} session(s): {} connects/s, {} in flight, reconnect {}", sessions.size(), options.connects_per_sec,
                 options.max_concurrent_connects, options.reconnect ? "on" : "off");
}

void RtspLoadTest::Stop() {
  Impl& m = *impl_;
  if (!m.running)
    return;
  m.manager.request_stop();
  if (m.manager.joinable())
    m.manager.join();
  for (auto& w : m.workers)
    w.request_stop();
  for (auto& w : m.workers)
    if (w.joinable())
      w.join();  // a connect in flight finishes first (bounded by its timeout)
  m.workers.clear();

  // Close every session in parallel (TEARDOWN may wait for the server).
  std::atomic<size_t> next{0};
  const size_t n = m.slots.size();
  {
    std::vector<std::jthread> closers;
    for (size_t t = 0; t < std::min<size_t>(32, n); ++t) {
      closers.emplace_back([&] {
        for (size_t i = next++; i < n; i = next++) {
          RtspSession& s = *m.slots[i]->session;
          s.Close();
          if (s.State() != SessionState::Failed)
            s.SetState(SessionState::Closed);
        }
      });
    }
  }
  m.Sample(SecondsSince(m.start_time));
  m.elapsed_at_stop = SecondsSince(m.start_time);
  m.running = false;
  BLAZE_LOG_INFO("[RTSP] stopped {} session(s)", n);
}

bool RtspLoadTest::Running() const { return impl_->running; }

double RtspLoadTest::ElapsedSec() const { return impl_->running ? SecondsSince(impl_->start_time) : impl_->elapsed_at_stop.load(); }

std::vector<RtspSessionStats> RtspLoadTest::Snapshot() const {
  std::vector<RtspSessionStats> out;
  out.reserve(impl_->slots.size());
  for (const auto& slot : impl_->slots)
    out.push_back(slot->session->Snapshot());
  return out;
}

std::vector<RtspLoadSample> RtspLoadTest::History() const {
  std::lock_guard<std::mutex> lock(impl_->history_mtx);
  return impl_->history;
}

// ---------------------------------------------------------------- results

namespace {
std::string CsvField(const std::string& s) {
  if (s.find_first_of(",\"\r\n") == std::string::npos)
    return s;
  std::string out = "\"";
  for (char c : s) {
    if (c == '"')
      out += '"';
    out += c;
  }
  return out + "\"";
}
}  // namespace

void WriteStatsCsv(std::ostream& out, const std::vector<RtspSessionStats>& stats) {
  out << "id,label,url,state,error,video_codec,width,height,video_frames,video_fps,avg_fps,video_mbps,key_interval_ms,gop_frames,"
         "audio_codec,audio_frames,rtp_packets,rtp_lost,rtp_loss_rate,rtp_reordered,rtp_duplicates,rtp_resyncs,ts_backwards,ts_gaps,"
         "jitter_ms,connect_ms,first_frame_ms,idle_ms,connects,disconnects,last_recovery_ms,replay_frame_number\n";
  for (const auto& s : stats) {
    out << s.id << ',' << CsvField(s.label) << ',' << CsvField(s.display_url) << ',' << SessionStateName(s.state) << ',' << CsvField(s.error) << ','
        << CsvField(s.video_codec) << ',' << s.width << ',' << s.height << ',' << s.video.frames << ',' << s.video.fps << ',' << s.avg_fps << ','
        << s.video.mbps << ',' << s.video.key_interval_ms << ',' << s.video.gop_frames << ',' << CsvField(s.audio_codec) << ',' << s.audio.frames
        << ',' << s.rtp_packets << ',' << s.rtp_lost << ',' << s.rtp_loss_rate << ',' << s.rtp_reordered << ',' << s.rtp_duplicates << ','
        << s.rtp_resyncs << ',' << s.video.ts_backwards << ',' << s.video.ts_gaps << ',' << s.video.jitter_ms << ',' << s.connect_ms << ','
        << s.first_frame_ms << ',' << s.idle_ms << ',' << s.connects << ',' << s.disconnects << ',' << s.last_recovery_ms << ','
        << s.replay_frame_number << '\n';
  }
}

// ---------------------------------------------------------------- URL helpers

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

namespace {
// "scheme://userinfo@host..." -> positions of userinfo [begin, at); npos when there is none.
bool FindUserInfo(const std::string& url, size_t& begin, size_t& at) {
  const size_t scheme = url.find("://");
  begin = scheme == std::string::npos ? 0 : scheme + 3;
  at = url.find('@', begin);
  const size_t slash = url.find('/', begin);
  return at != std::string::npos && (slash == std::string::npos || at < slash);
}
}  // namespace

std::string MaskCredentials(const std::string& url) {
  size_t begin, at;
  if (!FindUserInfo(url, begin, at))
    return url;
  const size_t colon = url.find(':', begin);
  if (colon == std::string::npos || colon > at)
    return url;  // user only, no password
  return url.substr(0, colon + 1) + "***" + url.substr(at);
}

std::string StripCredentials(const std::string& url) {
  size_t begin, at;
  if (!FindUserInfo(url, begin, at))
    return url;
  return url.substr(0, begin) + url.substr(at + 1);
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
