#pragma once
// RTSP load test: runs many RtspSessions against a server.
//
// - Connections are opened by a small worker pool, paced by `connects_per_sec` and limited to
//   `max_concurrent_connects` in flight (no connect storm, and Stop() only waits for those).
// - Connected sessions need no thread of ours: the RTSP library receives on its own threads.
// - Optional reconnect: failed / dropped sessions are reconnected after `reconnect_delay_ms`.
// - Every second an aggregate sample is kept for the graphs (History()).

#include <cstdint>
#include <istream>
#include <map>
#include <memory>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include "tester/rtsp_session.h"

namespace tester {

struct RtspLoadOptions {
  double connects_per_sec = 0;      // <= 0: start all at once
  int max_concurrent_connects = 32; // connects in flight (= worker threads)
  bool reconnect = false;
  int reconnect_delay_ms = 3000;
};

struct RtspLoadSample {
  double t_s = 0;  // since Start()
  double video_fps = 0;
  double mbps = 0;
  int playing = 0, connecting = 0, failed = 0;
  uint64_t rtp_lost = 0;  // total so far
};

class RtspLoadTest {
 public:
  RtspLoadTest();
  ~RtspLoadTest();
  RtspLoadTest(const RtspLoadTest&) = delete;
  RtspLoadTest& operator=(const RtspLoadTest&) = delete;

  void Start(const std::vector<RtspSessionConfig>& sessions, const RtspLoadOptions& options = {});
  void Stop();  // blocks: waits for connects in flight (<= timeout), then closes every session
  bool Running() const;
  double ElapsedSec() const;  // of the current / last run

  // Per-session results; still available after Stop() (until the next Start()).
  std::vector<RtspSessionStats> Snapshot() const;
  std::vector<RtspLoadSample> History() const;

  // Whole pictures of session `id` go to `feed` (every other session stops feeding). False: no such session.
  bool SetLiveFeed(int id, const std::shared_ptr<LiveFeed>& feed);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// ---- results ----
void WriteStatsCsv(std::ostream& out, const std::vector<RtspSessionStats>& stats);

// ---- URL helpers (pure, unit tested) ----
// Replaces {key} with vars[key]; unknown keys are left untouched.
std::string ExpandTemplate(const std::string& tmpl, const std::map<std::string, std::string>& vars);
// rtsp://user:secret@host -> rtsp://user:***@host
std::string MaskCredentials(const std::string& url);
// Removes "user[:pass]@" from an RTSP URL.
std::string StripCredentials(const std::string& url);

}  // namespace tester
