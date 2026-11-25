#pragma once
// Opens many RTSP sessions concurrently and tracks per-session statistics.
// Each session owns one thread that performs open -> play -> (wait) -> close, so the
// RTSPClient object is never touched from two threads at once.

#include <cstdint>
#include <istream>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace tester {

struct RtspSessionConfig {
  int id = 0;
  std::string label;        // e.g. "3 / primary"
  std::string url;          // may contain credentials - never shown in UI
  std::string display_url;  // masked
  int timeout_sec = 5;
};

enum class SessionState { Idle, Connecting, Playing, Failed, Closed };
const char* SessionStateName(SessionState s);

struct RtspSessionStats {
  int id = 0;
  std::string label;
  std::string display_url;
  SessionState state = SessionState::Idle;
  std::string error;
  uint64_t frames = 0;
  uint64_t bytes = 0;
  int64_t last_timestamp = 0;
  int64_t last_frame_number = 0;
  uint64_t drops = 0;          // gaps in the frame number sequence
  uint64_t reorders = 0;       // frame number went backwards
  double fps = 0.0;            // last completed 1s window
  double avg_fps = 0.0;        // frames / time since first frame
  double connect_ms = 0.0;     // openURL + playURL
  double first_frame_ms = 0.0; // start -> first video frame
  double idle_ms = 0.0;        // time since last frame
  int width = 0, height = 0;
};

class RtspLoadTest {
 public:
  RtspLoadTest();
  ~RtspLoadTest();
  RtspLoadTest(const RtspLoadTest&) = delete;
  RtspLoadTest& operator=(const RtspLoadTest&) = delete;

  void Start(const std::vector<RtspSessionConfig>& sessions);
  void Stop();  // blocks until every session is closed
  bool Running() const { return !sessions_.empty(); }
  std::vector<RtspSessionStats> Snapshot() const;

 private:
  struct Session;
  std::vector<std::unique_ptr<Session>> sessions_;
};

// ---- URL helpers (pure, unit tested) ----
// Replaces {key} with vars[key]; unknown keys are left untouched.
std::string ExpandTemplate(const std::string& tmpl, const std::map<std::string, std::string>& vars);
// rtsp://user:secret@host -> rtsp://user:***@host
std::string MaskCredentials(const std::string& url);
// Lines "ip,port[,...]"; blank lines and lines starting with '#' are skipped.
std::vector<std::pair<std::string, std::string>> ParseHostCsv(std::istream& in);

}  // namespace tester
