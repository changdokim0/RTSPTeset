#pragma once
#include <memory>
#include <string>
#include <vector>

#include "app_context.h"
#include "async_task.h"
#include "tester/rtsp_load_test.h"

// Opens N RTSP sessions (URL template or CSV host list) and shows live statistics.
class RtspPanel : public Panel {
 public:
  RtspPanel();
  ~RtspPanel() override;
  const char* Name() const override { return "RTSP Load Test"; }
  void Draw(AppContext& ctx) override;

 private:
  void Start(AppContext& ctx);
  void DrawStats();

  std::shared_ptr<tester::RtspLoadTest> test_;
  AsyncTask<bool> stop_task_;  // Stop() joins threads - keep the UI responsive
  int mode_ = 0;               // 0 = template, 1 = CSV
  std::string message_;
  bool message_ok_ = true;
  std::vector<tester::RtspSessionStats> stats_;
};
