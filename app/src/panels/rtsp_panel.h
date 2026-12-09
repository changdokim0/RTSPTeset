#pragma once
#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "app_context.h"
#include "async_task.h"
#include "panels/blaze_test_view.h"
#include "tester/rtsp_load_test.h"

// RTSP load test: N sessions (numbered URLs or Blaze channels), live or playback, paced connects,
// optional reconnect; live per-session statistics, aggregate graphs and CSV export.
class RtspPanel : public Panel {
 public:
  RtspPanel();
  ~RtspPanel() override;
  const char* Name() const override { return "RTSP Load Test"; }
  void Draw(AppContext& ctx) override;

 private:
  void Start(AppContext& ctx);
  void DrawSettings(AppContext& ctx, bool locked);
  void DrawCredentials(tester::RtspSettings& s);
  void DrawRunBar(AppContext& ctx, bool running, bool stopping);
  void DrawSummary();
  void DrawTable();
  void ExportCsv();
  void StartLive(AppContext& ctx);  // the selected session's live picture in the Frame Preview
  void SavePassword(const tester::RtspSettings& s);  // password_input_ -> user env var, then cleared

  std::shared_ptr<tester::RtspLoadTest> test_;
  BlazeTestView blaze_;
  std::string password_input_;  // typed password until saved; never stored in settings.ini
  AsyncTask<bool> stop_task_;  // Stop() joins threads - keep the UI responsive
  std::string message_;
  bool message_ok_ = true;
  int selected_id_ = -1;
  bool selection_changed_ = false;

  // refreshed a few times per second
  std::vector<tester::RtspSessionStats> stats_;
  std::vector<tester::RtspLoadSample> history_;
  std::chrono::steady_clock::time_point last_refresh_{};
};
