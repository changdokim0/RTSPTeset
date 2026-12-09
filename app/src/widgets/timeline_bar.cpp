#include "widgets/timeline_bar.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include "tester/time_util.h"
#include "widgets/ui_util.h"

namespace ui {

namespace {

constexpr int64_t kSecond = 1000;
constexpr int64_t kMinute = 60 * kSecond;
constexpr int64_t kHour = 60 * kMinute;
constexpr int64_t kDay = 24 * kHour;
constexpr int64_t kSteps[] = {kSecond,     5 * kSecond, 10 * kSecond, 30 * kSecond, kMinute,      5 * kMinute, 10 * kMinute,
                              30 * kMinute, kHour,       3 * kHour,    6 * kHour,    12 * kHour,   kDay,        7 * kDay};
constexpr double kMinSpanMs = 10.0 * kSecond;
constexpr double kMaxSpanMs = 60.0 * kDay;
constexpr float kMinTickSpacing = 90.0f;

int64_t LocalOffsetMs(uint64_t ms) {
  const auto as_utc = tester::ParseTime(tester::FormatLocal(ms) + "Z");
  return as_utc ? static_cast<int64_t>(*as_utc) - static_cast<int64_t>(ms) : 0;
}

std::string TickLabel(uint64_t ms, int64_t step, int64_t offset) {
  const std::string t = tester::FormatLocal(ms);
  if (step >= kDay || (static_cast<int64_t>(ms) + offset) % kDay == 0)
    return t.substr(5, 5);
  if (step < kMinute)
    return t.substr(11, 8);
  return t.substr(11, 5);
}

void SetWindow(TimelineWindow& w, double begin, double span) {
  span = std::clamp(span, kMinSpanMs, kMaxSpanMs);
  begin = std::max(0.0, begin);
  w.begin_ms = static_cast<uint64_t>(begin);
  w.end_ms = w.begin_ms + static_cast<uint64_t>(span);
}

}  // namespace

std::optional<uint64_t> TimelineBar(const char* id, const std::vector<TimelineRow>& rows, TimelineWindow& w, std::optional<uint64_t> cursor_ms) {
  if (w.end_ms <= w.begin_ms)
    return std::nullopt;
  ImGui::PushID(id);
  float label_w = 0.0f;
  for (const auto& r : rows)
    label_w = std::max(label_w, ImGui::CalcTextSize(r.label.c_str()).x);
  label_w = std::min(label_w, 240.0f) + ImGui::GetStyle().ItemSpacing.x * 2;
  const float ruler_h = ImGui::GetTextLineHeight() + 6.0f;
  const float row_h = ImGui::GetTextLineHeight() + 4.0f;
  const float row_step = row_h + 2.0f;
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const float width = std::max(ImGui::GetContentRegionAvail().x, label_w + 120.0f);
  const float height = ruler_h + static_cast<float>(rows.size()) * row_step;
  const float x0 = origin.x + label_w;
  const float x1 = origin.x + width;

  ImGui::InvisibleButton("##timeline", ImVec2(width, height));
  ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
  const bool hovered = ImGui::IsItemHovered();
  const ImGuiIO& io = ImGui::GetIO();
  const bool in_bars = io.MousePos.x >= x0 && io.MousePos.x < x1;
  auto ms_per_px = [&]() { return static_cast<double>(w.end_ms - w.begin_ms) / std::max(1.0f, x1 - x0); };
  auto to_ms = [&](float x) { return static_cast<double>(w.begin_ms) + (x - x0) * ms_per_px(); };

  std::optional<uint64_t> picked;
  if (hovered && in_bars && io.MouseWheel != 0.0f) {
    const double span = static_cast<double>(w.end_ms - w.begin_ms);
    const double anchor = to_ms(io.MousePos.x);
    const double new_span = std::clamp(span * std::pow(0.8, io.MouseWheel), kMinSpanMs, kMaxSpanMs);
    SetWindow(w, anchor - (anchor - static_cast<double>(w.begin_ms)) / span * new_span, new_span);
  }
  if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 4.0f) && io.MouseDelta.x != 0.0f)
    SetWindow(w, static_cast<double>(w.begin_ms) - io.MouseDelta.x * ms_per_px(), static_cast<double>(w.end_ms - w.begin_ms));
  if (ImGui::IsItemDeactivated() && in_bars && io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] < 16.0f)
    picked = static_cast<uint64_t>(std::max(0.0, to_ms(io.MousePos.x)));

  const double px = ms_per_px();
  auto to_x = [&](uint64_t ms) { return x0 + static_cast<float>((static_cast<double>(ms) - static_cast<double>(w.begin_ms)) / px); };
  const ImU32 text_col = ImGui::GetColorU32(ImGuiCol_Text);
  const ImU32 dim_col = ImGui::GetColorU32(ImGuiCol_TextDisabled);
  const ImU32 grid_col = ImGui::GetColorU32(ImGuiCol_Separator, 0.6f);
  const ImU32 bg_col = ImGui::GetColorU32(ImGuiCol_FrameBg);
  const ImU32 range_col = IM_COL32(70, 160, 230, 255);
  const ImU32 error_col = ImGui::GetColorU32(ColorError());
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->PushClipRect(origin, ImVec2(x1, origin.y + height), true);

  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows[i];
    const float y = origin.y + ruler_h + static_cast<float>(i) * row_step;
    dl->PushClipRect(ImVec2(origin.x, y), ImVec2(x0 - 4.0f, y + row_h), true);
    dl->AddText(ImVec2(origin.x, y + 2.0f), text_col, row.label.c_str());
    dl->PopClipRect();
    dl->AddRectFilled(ImVec2(x0, y), ImVec2(x1, y + row_h), bg_col);
    if (!row.error.empty()) {
      dl->AddText(ImVec2(x0 + 4.0f, y + 2.0f), error_col, row.error.c_str());
      continue;
    }
    for (const auto& r : row.ranges) {
      if (r.end_ms <= w.begin_ms || r.begin_ms >= w.end_ms)
        continue;
      const float a = std::max(x0, to_x(r.begin_ms));
      const float b = std::min(x1, to_x(r.end_ms));
      dl->AddRectFilled(ImVec2(a, y + 2.0f), ImVec2(std::max(b, a + 1.0f), y + row_h - 2.0f), row.color ? row.color : range_col);
    }
  }

  const int64_t offset = LocalOffsetMs((w.begin_ms + w.end_ms) / 2);
  int64_t step = kSteps[std::size(kSteps) - 1];
  for (int64_t s : kSteps)
    if (static_cast<double>(s) / px >= kMinTickSpacing) {
      step = s;
      break;
    }
  const int64_t local_begin = static_cast<int64_t>(w.begin_ms) + offset;
  for (int64_t t = local_begin - ((local_begin % step) + step) % step; t - offset < static_cast<int64_t>(w.end_ms); t += step) {
    if (t - offset < static_cast<int64_t>(w.begin_ms))
      continue;
    const uint64_t ms = static_cast<uint64_t>(t - offset);
    const float x = to_x(ms);
    dl->AddLine(ImVec2(x, origin.y + ruler_h - 4.0f), ImVec2(x, origin.y + height), grid_col);
    dl->AddText(ImVec2(x + 3.0f, origin.y), dim_col, TickLabel(ms, step, offset).c_str());
  }

  if (cursor_ms && *cursor_ms >= w.begin_ms && *cursor_ms < w.end_ms) {
    const float x = to_x(*cursor_ms);
    dl->AddLine(ImVec2(x, origin.y), ImVec2(x, origin.y + height), IM_COL32(250, 200, 60, 255), 2.0f);
  }
  if (hovered && in_bars) {
    const float x = io.MousePos.x;
    dl->AddLine(ImVec2(x, origin.y + ruler_h), ImVec2(x, origin.y + height), text_col);
    const uint64_t ms = static_cast<uint64_t>(std::max(0.0, to_ms(x)));
    ImGui::BeginTooltip();
    ImGui::TextUnformatted(tester::FormatLocal(ms).c_str());
    const float row_pos = (io.MousePos.y - origin.y - ruler_h) / row_step;
    if (row_pos >= 0.0f && static_cast<size_t>(row_pos) < rows.size()) {
      const auto& row = rows[static_cast<size_t>(row_pos)];
      const char* state = !row.error.empty() ? row.error.c_str() : tester::ContainsTime(row.ranges, ms) ? "recorded" : "no recording";
      ImGui::Text("%s: %s", row.label.c_str(), state);
    }
    ImGui::TextDisabled("click: set start   wheel: zoom   drag: pan");
    ImGui::EndTooltip();
  }
  dl->PopClipRect();
  ImGui::PopID();
  return picked;
}

}  // namespace ui
