#pragma once
#include <vector>

#include "app_context.h"
#include "imgui.h"
#include "tester/log_buffer.h"

// Shows BlazeLogger output (archive_manager + tester logs).
class LogPanel : public Panel {
 public:
  const char* Name() const override { return "Log"; }
  void Draw(AppContext& ctx) override;

 private:
  std::vector<tester::LogEntry> entries_;
  uint64_t version_ = 0;
  ImGuiTextFilter filter_;
  int min_level_ = 1;  // debug
  bool auto_scroll_ = true;
};
