#pragma once
#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "app_context.h"
#include "async_task.h"
#include "tester/rtsp_load_test.h"

// RTSP load test: N sessions (URL template or CSV host list), live or playback, paced connects,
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
  void DrawRunBar(AppContext& ctx, bool running, bool stopping);
  void DrawSummary();
  void DrawTable();
  void ExportCsv();

  std::shared_ptr<tester::RtspLoadTest> test_;
  AsyncTask<bool> stop_task_;  // Stop() joins threads - keep the UI responsive
  int mode_ = 0;               // 0 = template, 1 = CSV
  std::string message_;
  bool message_ok_ = true;

  // refreshed a few times per second
  std::vector<tester::RtspSessionStats> stats_;
  std::vector<tester::RtspLoadSample> history_;
  std::chrono::steady_clock::time_point last_refresh_{};
};
