#pragma once
#include <string>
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
  std::vector<int> visible_;  // indices into entries_ that pass level/text filters
  uint64_t version_ = 0;
  uint64_t visible_version_ = 0;
  int visible_level_ = -1;
  std::string visible_filter_;
  ImGuiTextFilter filter_;
  int min_level_ = 1;  // debug
  bool auto_scroll_ = true;
};
