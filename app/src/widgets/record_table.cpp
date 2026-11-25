#include "widgets/record_table.h"

#include <algorithm>
#include <map>

#include "imgui.h"
#include "tester/time_util.h"
#include "widgets/ui_util.h"

using tester::FrameRecord;
using tester::RecordKind;

void RecordTable::Reset() {
  built_for_ = nullptr;
  built_size_ = SIZE_MAX;
  visible_.clear();
  delta_.clear();
  selected_.reset();
  anchor_.reset();
}

void RecordTable::Select(size_t record) {
  selected_ = record;
  anchor_ = record;
  scroll_to_selected_ = true;
}

bool RecordTable::Passes(const FrameRecord& r) const {
  switch (r.kind) {
    case RecordKind::Video:
      if (!filter_.video)
        return false;
      return !filter_.key_frames_only || r.IsKeyFrame();
    case RecordKind::Audio: return filter_.audio && !filter_.key_frames_only;
    case RecordKind::Meta: return filter_.meta && !filter_.key_frames_only;
    default: return filter_.other && !filter_.key_frames_only;
  }
}

void RecordTable::Rebuild(const std::vector<FrameRecord>& records) {
  visible_.clear();
  visible_.reserve(records.size());
  delta_.assign(records.size(), 0);
  std::map<RecordKind, uint64_t> prev;
  for (size_t i = 0; i < records.size(); ++i) {
    const auto& r = records[i];
    auto it = prev.find(r.kind);
    delta_[i] = it == prev.end() ? 0 : static_cast<int64_t>(r.timestamp_ms) - static_cast<int64_t>(it->second);
    prev[r.kind] = r.timestamp_ms;
    if (Passes(r))
      visible_.push_back(i);
  }
  built_for_ = &records;
  built_size_ = records.size();
  built_filter_ = filter_;
  if (selected_ && *selected_ >= records.size()) {
    selected_.reset();
    anchor_.reset();
  }
}

std::string RecordTable::SelectionAsTsv(const std::vector<FrameRecord>& records) const {
  if (!selected_ || records.empty())
    return {};
  size_t a = anchor_.value_or(*selected_), b = *selected_;
  if (a > b)
    std::swap(a, b);
  std::string out = tester::ToTsvHeader() + "\n";
  for (size_t idx : visible_) {
    if (idx < a || idx > b)
      continue;
    out += tester::ToTsvRow(records[idx], idx < delta_.size() ? delta_[idx] : 0) + "\n";
  }
  return out;
}

std::string RecordTable::AllAsTsv(const std::vector<FrameRecord>& records) {
  std::string out = tester::ToTsvHeader() + "\n";
  std::map<RecordKind, uint64_t> prev;
  for (const auto& r : records) {
    auto it = prev.find(r.kind);
    int64_t d = it == prev.end() ? 0 : static_cast<int64_t>(r.timestamp_ms) - static_cast<int64_t>(it->second);
    prev[r.kind] = r.timestamp_ms;
    out += tester::ToTsvRow(r, d) + "\n";
  }
  return out;
}

bool RecordTable::Draw(const char* id, const std::vector<FrameRecord>& records, float height) {
  ImGui::PushID(id);
  ImGui::Checkbox("Video", &filter_.video);
  ImGui::SameLine();
  ImGui::Checkbox("Audio", &filter_.audio);
  ImGui::SameLine();
  ImGui::Checkbox("Meta", &filter_.meta);
  ImGui::SameLine();
  ImGui::Checkbox("Other", &filter_.other);
  ImGui::SameLine();
  ImGui::Checkbox("I-frames only", &filter_.key_frames_only);

  if (built_for_ != &records || built_size_ != records.size() || !(built_filter_ == filter_))
    Rebuild(records);

  ImGui::SameLine();
  ImGui::TextDisabled("| %zu / %zu rows", visible_.size(), records.size());
  ui::HelpMarker("Click: select, Shift+Click / Shift+Arrows: range, Up/Down/PgUp/PgDn/Home/End: move, Ctrl+C: copy rows as TSV.");

  bool changed = false;
  const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                                ImGuiTableFlags_BordersV | ImGuiTableFlags_Resizable | ImGuiTableFlags_Hideable |
                                ImGuiTableFlags_SizingFixedFit;
  if (ImGui::BeginTable("records", 11, flags, ImVec2(0, height))) {
    ImGui::TableSetupScrollFreeze(1, 1);
    ImGui::TableSetupColumn("#");
    ImGui::TableSetupColumn("Group");
    ImGui::TableSetupColumn("Type");
    ImGui::TableSetupColumn("Codec");
    ImGui::TableSetupColumn("Frame");
    ImGui::TableSetupColumn("Resolution");
    ImGui::TableSetupColumn("Packet");
    ImGui::TableSetupColumn("Epoch ms");
    ImGui::TableSetupColumn("Delta ms");
    ImGui::TableSetupColumn("UTC");
    ImGui::TableSetupColumn("Local");
    ImGui::TableHeadersRow();

    // ---- keyboard ----
    std::optional<size_t> sel_pos;
    if (selected_) {
      auto it = std::lower_bound(visible_.begin(), visible_.end(), *selected_);
      if (it != visible_.end() && *it == *selected_)
        sel_pos = static_cast<size_t>(it - visible_.begin());
    }
    if (ImGui::IsWindowFocused() && !ImGui::GetIO().WantTextInput && !visible_.empty()) {
      const int page = std::max(1, static_cast<int>(ImGui::GetWindowHeight() / ImGui::GetTextLineHeightWithSpacing()) - 2);
      long long pos = sel_pos ? static_cast<long long>(*sel_pos) : -1;
      long long next = pos;
      if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) next = pos + 1;
      if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) next = pos - 1;
      if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) next = pos + page;
      if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) next = pos - page;
      if (ImGui::IsKeyPressed(ImGuiKey_Home)) next = 0;
      if (ImGui::IsKeyPressed(ImGuiKey_End)) next = static_cast<long long>(visible_.size()) - 1;
      if (next != pos) {
        next = std::clamp(next, 0LL, static_cast<long long>(visible_.size()) - 1);
        selected_ = visible_[static_cast<size_t>(next)];
        if (!ImGui::GetIO().KeyShift || !anchor_)
          anchor_ = selected_;
        sel_pos = static_cast<size_t>(next);
        scroll_to_selected_ = true;
        changed = true;
      }
      if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_C))
        ImGui::SetClipboardText(SelectionAsTsv(records).c_str());
    }

    size_t lo = 0, hi = 0;
    if (selected_) {
      lo = std::min(anchor_.value_or(*selected_), *selected_);
      hi = std::max(anchor_.value_or(*selected_), *selected_);
    }

    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(visible_.size()));
    if (scroll_to_selected_ && sel_pos)
      clipper.IncludeItemByIndex(static_cast<int>(*sel_pos));
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const size_t idx = visible_[static_cast<size_t>(row)];
        const FrameRecord& r = records[idx];
        ImGui::TableNextRow();
        if (r.IsKeyFrame())
          ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, IM_COL32(60, 90, 140, 90));

        ImGui::TableSetColumnIndex(0);
        char label[32];
        snprintf(label, sizeof(label), "%zu##r", idx);
        const bool is_sel = selected_ && idx >= lo && idx <= hi;
        if (ImGui::Selectable(label, is_sel, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap)) {
          if (ImGui::GetIO().KeyShift && selected_) {
            selected_ = idx;
          } else {
            selected_ = idx;
            anchor_ = idx;
          }
          changed = true;
        }
        if (scroll_to_selected_ && sel_pos && static_cast<size_t>(row) == *sel_pos) {
          ImGui::SetScrollHereY(0.5f);
          scroll_to_selected_ = false;
        }
        if (ImGui::BeginPopupContextItem()) {
          if (!is_sel) {
            selected_ = anchor_ = idx;
            changed = true;
          }
          if (ImGui::MenuItem("Copy selected rows (TSV)"))
            ImGui::SetClipboardText(SelectionAsTsv(records).c_str());
          if (ImGui::MenuItem("Copy epoch ms"))
            ImGui::SetClipboardText(std::to_string(r.timestamp_ms).c_str());
          if (ImGui::MenuItem("Copy all rows (TSV)"))
            ImGui::SetClipboardText(AllAsTsv(records).c_str());
          ImGui::EndPopup();
        }

        const bool video = r.IsVideo();
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%zu", r.group_index);
        ImGui::TableSetColumnIndex(2);
        if (r.kind == RecordKind::Audio)
          ImGui::TextColored(ImVec4(0.6f, 0.85f, 1.0f, 1.0f), "Audio");
        else if (r.kind == RecordKind::Meta)
          ImGui::TextColored(ImVec4(0.9f, 0.8f, 0.5f, 1.0f), "Meta");
        else
          ImGui::TextUnformatted(tester::KindName(r.kind));
        ImGui::TableSetColumnIndex(3);
        if (video) ImGui::TextUnformatted(tester::CodecName(r.codec));
        ImGui::TableSetColumnIndex(4);
        if (video) ImGui::TextUnformatted(tester::FrameTypeName(r.frame_type));
        ImGui::TableSetColumnIndex(5);
        if (video) ImGui::Text("%ux%u", r.width, r.height);
        ImGui::TableSetColumnIndex(6);
        ImGui::Text("%u", r.packet_size);
        ImGui::TableSetColumnIndex(7);
        ImGui::Text("%llu", static_cast<unsigned long long>(r.timestamp_ms));
        ImGui::TableSetColumnIndex(8);
        const int64_t d = idx < delta_.size() ? delta_[idx] : 0;
        if (d < 0)
          ImGui::TextColored(ui::ColorError(), "%lld", static_cast<long long>(d));
        else
          ImGui::Text("%lld", static_cast<long long>(d));
        ImGui::TableSetColumnIndex(9);
        ImGui::TextUnformatted(tester::FormatUtc(r.timestamp_ms).c_str());
        ImGui::TableSetColumnIndex(10);
        ImGui::TextUnformatted(tester::FormatLocal(r.timestamp_ms).c_str());
      }
    }
    if (!sel_pos)
      scroll_to_selected_ = false;
    ImGui::EndTable();
  }
  ImGui::PopID();
  return changed;
}
