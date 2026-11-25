#include "panels/log_panel.h"

#include "widgets/ui_util.h"

void LogPanel::Draw(AppContext& ctx) {
  if (!ImGui::Begin(Name(), &visible)) {
    ImGui::End();
    return;
  }
  if (ctx.log)
    version_ = ctx.log->CopyIfChanged(version_, entries_);

  const char* levels[] = {"trace", "debug", "info", "warn", "error", "critical"};
  ImGui::SetNextItemWidth(100);
  ImGui::Combo("Level", &min_level_, levels, 6);
  ImGui::SameLine();
  filter_.Draw("Filter", 220);
  ImGui::SameLine();
  ImGui::Checkbox("Auto-scroll", &auto_scroll_);
  ImGui::SameLine();
  if (ImGui::Button("Clear") && ctx.log)
    ctx.log->Clear();
  ImGui::SameLine();
  if (ImGui::Button("Copy")) {
    std::string all;
    for (const auto& e : entries_)
      if (e.level >= min_level_ && filter_.PassFilter(e.text.c_str()))
        all += e.text + "\n";
    ImGui::SetClipboardText(all.c_str());
  }
  ImGui::Separator();

  ImGui::BeginChild("log_lines", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
  auto draw_line = [](const tester::LogEntry& e) {
    ImVec4 c = e.level >= spdlog::level::err ? ui::ColorError() : e.level == spdlog::level::warn ? ui::ColorWarn()
             : e.level <= spdlog::level::debug                                                ? ui::ColorDim()
                                                                                              : ImGui::GetStyleColorVec4(ImGuiCol_Text);
    ImGui::TextColored(c, "%s", e.text.c_str());
  };
  // Rebuild the filtered index only when the log or the filters change, then draw just the
  // visible lines (the buffer holds up to 20k entries).
  if (visible_version_ != version_ || visible_level_ != min_level_ || visible_filter_ != filter_.InputBuf) {
    visible_.clear();
    for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
      const auto& e = entries_[static_cast<size_t>(i)];
      if (e.level >= min_level_ && filter_.PassFilter(e.text.c_str()))
        visible_.push_back(i);
    }
    visible_version_ = version_;
    visible_level_ = min_level_;
    visible_filter_ = filter_.InputBuf;
  }
  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(visible_.size()));
  while (clipper.Step())
    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
      draw_line(entries_[static_cast<size_t>(visible_[static_cast<size_t>(i)])]);
  if (auto_scroll_ && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 5.0f)
    ImGui::SetScrollHereY(1.0f);
  ImGui::EndChild();
  ImGui::End();
}
