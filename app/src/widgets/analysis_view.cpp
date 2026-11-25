#include "widgets/analysis_view.h"

#include "imgui.h"
#include "tester/time_util.h"
#include "widgets/ui_util.h"

using tester::Severity;

std::optional<size_t> DrawAnalysis(const tester::AnalysisReport& rep) {
  std::optional<size_t> clicked;
  if (rep.total == 0) {
    ImGui::TextDisabled("No records.");
    return clicked;
  }

  const size_t errors = rep.CountIssues(Severity::Error);
  const size_t warnings = rep.CountIssues(Severity::Warning);
  if (errors)
    ImGui::TextColored(ui::ColorError(), "FAIL: %zu error(s), %zu warning(s)", errors, warnings);
  else if (warnings)
    ImGui::TextColored(ui::ColorWarn(), "WARN: %zu warning(s)", warnings);
  else
    ImGui::TextColored(ui::ColorOk(), "PASS: no errors or warnings");

  if (ImGui::BeginTable("summary", 4, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp)) {
    auto cell = [](const char* k, const std::string& v) {
      ImGui::TableNextColumn();
      ImGui::TextDisabled("%s", k);
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(v.c_str());
    };
    cell("Records", std::to_string(rep.total));
    cell("Bytes", std::to_string(rep.total_bytes));
    cell("Video", std::to_string(rep.video));
    cell("I-frames", std::to_string(rep.key_frames));
    cell("Audio", std::to_string(rep.audio));
    cell("Meta", std::to_string(rep.meta));
    char buf[64];
    snprintf(buf, sizeof(buf), "%.2f", rep.video_fps);
    cell("Video fps", buf);
    snprintf(buf, sizeof(buf), "%zu / %.1f / %zu", rep.min_gop, rep.avg_gop, rep.max_gop);
    cell("GOP min/avg/max", buf);
    cell("First", tester::FormatLocal(rep.first_ms));
    cell("Last", tester::FormatLocal(rep.last_ms));
    snprintf(buf, sizeof(buf), "%.3f s", (rep.last_ms - rep.first_ms) / 1000.0);
    cell("Span", buf);
    cell("GOPs", std::to_string(rep.gops.size()));
    ImGui::EndTable();
  }

  if (ImGui::BeginTabBar("analysis_tabs")) {
    char issues_label[64];
    snprintf(issues_label, sizeof(issues_label), "Issues (%zu)###issues", rep.issues.size());
    if (ImGui::BeginTabItem(issues_label)) {
      if (ImGui::BeginTable("issues", 3, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Severity", ImGuiTableColumnFlags_WidthFixed, 70);
        ImGui::TableSetupColumn("Record", ImGuiTableColumnFlags_WidthFixed, 70);
        ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rep.issues.size()));
        while (clipper.Step()) {
          for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const auto& is = rep.issues[static_cast<size_t>(i)];
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImVec4 c = is.severity == Severity::Error ? ui::ColorError() : is.severity == Severity::Warning ? ui::ColorWarn() : ui::ColorDim();
            char label[48];
            snprintf(label, sizeof(label), "%s##i%d", tester::SeverityName(is.severity), i);
            ImGui::PushStyleColor(ImGuiCol_Text, c);
            if (ImGui::Selectable(label, false, ImGuiSelectableFlags_SpanAllColumns))
              clicked = is.record_index;
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%zu", is.record_index);
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(is.message.c_str());
          }
        }
        ImGui::EndTable();
      }
      ImGui::EndTabItem();
    }
    char gops_label[64];
    snprintf(gops_label, sizeof(gops_label), "GOPs (%zu)###gops", rep.gops.size());
    if (ImGui::BeginTabItem(gops_label)) {
      if (ImGui::BeginTable("gops", 5, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("#");
        ImGui::TableSetupColumn("I-frame record");
        ImGui::TableSetupColumn("Frames");
        ImGui::TableSetupColumn("Duration ms");
        ImGui::TableSetupColumn("Begin (local)");
        ImGui::TableHeadersRow();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rep.gops.size()));
        while (clipper.Step()) {
          for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const auto& g = rep.gops[static_cast<size_t>(i)];
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            char label[32];
            snprintf(label, sizeof(label), "%d##g", i);
            if (ImGui::Selectable(label, false, ImGuiSelectableFlags_SpanAllColumns))
              clicked = g.start_record;
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%zu", g.start_record);
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%zu", g.frame_count);
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%llu", static_cast<unsigned long long>(g.end_ms - g.begin_ms));
            ImGui::TableSetColumnIndex(4);
            ImGui::TextUnformatted(tester::FormatLocal(g.begin_ms).c_str());
          }
        }
        ImGui::EndTable();
      }
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  return clicked;
}
