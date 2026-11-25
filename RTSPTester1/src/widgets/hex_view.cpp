#include "widgets/hex_view.h"

#include <algorithm>
#include <cstdio>

#include "imgui.h"
#include "misc/cpp/imgui_stdlib.h"
#include "tester/hex_util.h"
#include "widgets/ui_util.h"

namespace {
constexpr int kBytesPerRow = 16;
constexpr size_t kMaxMatches = 100000;
const char kHexDigits[] = "0123456789ABCDEF";
}  // namespace

void HexView::SetData(const uint8_t* data, size_t size) {
  if (data == data_ && size == size_)
    return;
  data_ = data;
  size_ = size;
  cursor_ = anchor_ = 0;
  dragging_ = false;
  search_key_.clear();  // re-run the current search on the new bytes
  match_index_ = -1;
  scroll_target_ = 0;
  scroll_center_ = false;
}

void HexView::SetCursor(size_t offset, bool extend) {
  if (size_ == 0)
    return;
  cursor_ = std::min(offset, size_ - 1);
  if (!extend)
    anchor_ = cursor_;
  scroll_target_ = cursor_;
  scroll_center_ = false;
}

// Selects rows [from_row .. to_row] (either order); the cursor ends on the `to_row` side.
void HexView::SelectRows(size_t from_row, size_t to_row) {
  if (size_ == 0)
    return;
  auto row_start = [](size_t r) { return r * kBytesPerRow; };
  auto row_end = [this](size_t r) { return std::min(r * kBytesPerRow + kBytesPerRow - 1, size_ - 1); };
  if (to_row >= from_row) {
    anchor_ = row_start(from_row);
    cursor_ = row_end(to_row);
  } else {
    anchor_ = row_end(from_row);
    cursor_ = row_start(to_row);
  }
  match_index_ = -1;
}

void HexView::MoveCursor(long long delta, bool extend) {
  long long next = static_cast<long long>(cursor_) + delta;
  next = std::clamp(next, 0LL, static_cast<long long>(size_) - 1);
  SetCursor(static_cast<size_t>(next), extend);
}

void HexView::UpdateSearch() {
  char key_suffix[96];
  snprintf(key_suffix, sizeof(key_suffix), "|%d|%d|%p|%zu", search_mode_, ignore_case_ ? 1 : 0, static_cast<const void*>(data_), size_);
  const std::string key = search_ + key_suffix;
  if (key == search_key_)
    return;
  const bool text_changed = search_key_.rfind(search_ + "|", 0) != 0;
  search_key_ = key;
  matches_.clear();
  match_len_ = 0;
  match_index_ = -1;
  search_error_.clear();
  if (search_.empty() || !data_)
    return;

  std::vector<uint8_t> pattern;
  if (search_mode_ == 0) {
    auto bytes = tester::ParseHexBytes(search_);
    if (!bytes) {
      search_error_ = "invalid hex (e.g. 00 00 01)";
      return;
    }
    pattern = std::move(*bytes);
  } else {
    pattern.assign(search_.begin(), search_.end());  // UTF-8 bytes
  }
  matches_ = tester::FindAll(data_, size_, pattern, search_mode_ == 1 && ignore_case_, kMaxMatches);
  match_len_ = pattern.size();
  if (text_changed && !matches_.empty()) {
    // incremental search: jump to the first match at/after the cursor
    auto it = std::lower_bound(matches_.begin(), matches_.end(), SelMin());
    JumpToMatch(it == matches_.end() ? 0 : static_cast<int>(it - matches_.begin()));
  }
}

void HexView::JumpToMatch(int index) {
  if (matches_.empty())
    return;
  match_index_ = (index % static_cast<int>(matches_.size()) + static_cast<int>(matches_.size())) % static_cast<int>(matches_.size());
  const size_t m = matches_[static_cast<size_t>(match_index_)];
  anchor_ = m;
  cursor_ = std::min(m + match_len_ - 1, size_ - 1);
  scroll_target_ = m;
  scroll_center_ = true;
}

void HexView::FindNext(bool forward) {
  if (matches_.empty())
    return;
  if (match_index_ < 0) {
    auto it = forward ? std::upper_bound(matches_.begin(), matches_.end(), cursor_)
                      : std::lower_bound(matches_.begin(), matches_.end(), SelMin());
    int idx = static_cast<int>(it - matches_.begin());
    JumpToMatch(forward ? idx : idx - 1);
  } else {
    JumpToMatch(match_index_ + (forward ? 1 : -1));
  }
}

bool HexView::IsMatch(size_t offset, bool* current) const {
  *current = false;
  if (matches_.empty())
    return false;
  auto it = std::upper_bound(matches_.begin(), matches_.end(), offset);
  if (it == matches_.begin())
    return false;
  --it;  // last match starting at or before `offset`; all matches have the same length
  if (offset >= *it + match_len_)
    return false;
  // With overlapping matches the byte may also belong to the current one.
  if (match_index_ >= 0) {
    const size_t cur = matches_[static_cast<size_t>(match_index_)];
    *current = offset >= cur && offset < cur + match_len_;
  }
  return true;
}

void HexView::DrawToolbar() {
  ImGui::SetNextItemWidth(70);
  const char* modes[] = {"Hex", "Text"};
  ImGui::Combo("##mode", &search_mode_, modes, 2);
  ImGui::SameLine();
  if (focus_search_) {
    ImGui::SetKeyboardFocusHere();
    focus_search_ = false;
  }
  ImGui::SetNextItemWidth(220);
  const bool enter = ImGui::InputTextWithHint("##find", search_mode_ == 0 ? "find hex: 00 00 01" : "find text", &search_,
                                              ImGuiInputTextFlags_EnterReturnsTrue);
  if (enter) {
    FindNext(!ImGui::GetIO().KeyShift);
    ImGui::SetKeyboardFocusHere(-1);  // keep typing / pressing Enter
  }
  if (search_mode_ == 1) {
    ImGui::SameLine();
    ImGui::Checkbox("Ignore case", &ignore_case_);
  }
  UpdateSearch();
  ImGui::SameLine();
  {
    ui::DisabledScope d(matches_.empty());
    if (ImGui::ArrowButton("##prev", ImGuiDir_Up))
      FindNext(false);
    ImGui::SetItemTooltip("Previous match (Shift+Enter)");
    ImGui::SameLine();
    if (ImGui::ArrowButton("##next", ImGuiDir_Down))
      FindNext(true);
    ImGui::SetItemTooltip("Next match (Enter)");
  }
  ImGui::SameLine();
  if (!search_error_.empty())
    ImGui::TextColored(ui::ColorError(), "%s", search_error_.c_str());
  else if (!search_.empty())
    ImGui::TextColored(matches_.empty() ? ui::ColorError() : ui::ColorDim(), "%d / %zu%s", match_index_ + 1, matches_.size(),
                       matches_.size() >= kMaxMatches ? "+" : "");

  ImGui::SameLine();
  ImGui::TextDisabled("|");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(110);
  bool go = ImGui::InputTextWithHint("##goto", "offset (hex)", &goto_, ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SameLine();
  go |= ImGui::Button("Go");
  if (go && !goto_.empty()) {
    std::string s = goto_;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
      s = s.substr(2);
    char* end = nullptr;
    unsigned long long v = std::strtoull(s.c_str(), &end, 16);
    if (end && *end == '\0') {
      SetCursor(static_cast<size_t>(v), false);
      scroll_center_ = true;
    }
  }
  ImGui::SameLine();
  ui::HelpMarker("Click / drag to select, Shift+click to extend.\n"
                 "Arrows, PgUp/PgDn, Home/End (Ctrl: start/end of data), Shift to extend.\n"
                 "Ctrl+A select all, Ctrl+C copy as hex, Ctrl+F find. Right-click for more copy options.");
}

void HexView::DrawContextMenu() {
  const size_t a = SelMin(), n = SelMax() - SelMin() + 1;
  ImGui::TextDisabled("%zu byte(s) selected", n);
  ImGui::Separator();
  if (ImGui::MenuItem("Copy as hex", "Ctrl+C"))
    ImGui::SetClipboardText(tester::BytesToHex(data_ + a, n).c_str());
  if (ImGui::MenuItem("Copy as hex (no spaces)"))
    ImGui::SetClipboardText(tester::BytesToHex(data_ + a, n, 0).c_str());
  if (ImGui::MenuItem("Copy as ASCII"))
    ImGui::SetClipboardText(tester::BytesToAscii(data_ + a, n).c_str());
  if (ImGui::MenuItem("Copy as C array"))
    ImGui::SetClipboardText(tester::BytesToCArray(data_ + a, n).c_str());
  char off[32];
  snprintf(off, sizeof(off), "0x%zX", a);
  if (ImGui::MenuItem("Copy offset", off))
    ImGui::SetClipboardText(off);
  ImGui::Separator();
  if (ImGui::MenuItem("Select all", "Ctrl+A")) {
    anchor_ = 0;
    cursor_ = size_ - 1;
  }
  if (ImGui::MenuItem("Copy all as hex"))
    ImGui::SetClipboardText(tester::BytesToHex(data_, size_).c_str());
}

void HexView::DrawStatus() {
  auto u = [&](int bytes, bool be) -> std::string {
    auto v = tester::ReadUInt(data_, size_, cursor_, bytes, be);
    return v ? std::to_string(*v) : std::string("-");
  };
  ImGui::TextDisabled("Size %zu | Cursor 0x%zX (%zu) | Sel 0x%zX-0x%zX (%zu) | u8 %s | u16 LE %s BE %s | u32 LE %s BE %s", size_, cursor_,
                      cursor_, SelMin(), SelMax(), SelMax() - SelMin() + 1, u(1, false).c_str(), u(2, false).c_str(), u(2, true).c_str(),
                      u(4, false).c_str(), u(4, true).c_str());
}

void HexView::Draw(const char* id) {
  ImGui::PushID(id);
  if (!data_ || size_ == 0) {
    ImGui::TextDisabled("(no payload)");
    ImGui::PopID();
    return;
  }
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_F))
    focus_search_ = true;
  DrawToolbar();

  // Metrics: every glyph is placed in its own cell, so a proportional font still lines up.
  float digit_w = 0.0f;
  for (int i = 0; i < 16; ++i) {
    char s[2] = {kHexDigits[i], 0};
    digit_w = std::max(digit_w, ImGui::CalcTextSize(s).x);
  }
  const float cell_w = digit_w * 3.0f;  // "FF "
  const float gap = digit_w;            // between byte 7 and 8
  const float hex_w = cell_w * kBytesPerRow + gap - digit_w;
  const float ascii_cw = std::max(ImGui::CalcTextSize("W").x, digit_w * 1.2f);
  const float ascii_w = ascii_cw * kBytesPerRow;
  const float offset_w = digit_w * 8.0f;
  const float line_h = ImGui::GetTextLineHeight();

  const ImU32 col_text = ImGui::GetColorU32(ImGuiCol_Text);
  const ImU32 col_dim = ImGui::GetColorU32(ImGuiCol_TextDisabled);
  const ImU32 col_sel = ImGui::GetColorU32(ImGuiCol_TextSelectedBg);
  const ImU32 col_match = IM_COL32(200, 160, 40, 80);
  const ImU32 col_match_cur = IM_COL32(240, 170, 20, 170);
  const ImU32 col_cursor = IM_COL32(255, 255, 255, 190);
  const ImU32 col_hover = IM_COL32(255, 255, 255, 40);

  const size_t rows = (size_ + kBytesPerRow - 1) / kBytesPerRow;
  const float status_h = ImGui::GetFrameHeightWithSpacing();
  const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX | ImGuiTableFlags_BordersOuter |
                                ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit;
  if (ImGui::BeginTable("hex", 3, flags, ImVec2(0, -status_h))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Offset", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, offset_w);
    ImGui::TableSetupColumn("Hex", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, hex_w);
    ImGui::TableSetupColumn("ASCII", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, ascii_w);

    // Header: byte-column labels aligned with the cells below.
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    ImGui::TableSetColumnIndex(0);
    ImGui::TableHeader("Offset");
    ImGui::TableSetColumnIndex(1);
    {
      ImVec2 p = ImGui::GetCursorScreenPos();
      ImGui::TableHeader("##hexhdr");
      ImDrawList* dl = ImGui::GetWindowDrawList();
      for (int i = 0; i < kBytesPerRow; ++i) {
        char s[3] = {kHexDigits[(i >> 4) & 15], kHexDigits[i & 15], 0};
        dl->AddText(ImVec2(p.x + i * cell_w + (i >= 8 ? gap : 0.0f), p.y), col_dim, s);
      }
    }
    ImGui::TableSetColumnIndex(2);
    ImGui::TableHeader("ASCII");

    // ---- keyboard ----
    ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsWindowFocused() && !io.WantTextInput) {
      const bool shift = io.KeyShift;
      const int page = std::max(1, static_cast<int>((ImGui::GetWindowHeight() / std::max(row_h_, 1.0f))) - 2);
      if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) MoveCursor(1, shift);
      if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) MoveCursor(-1, shift);
      if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) MoveCursor(kBytesPerRow, shift);
      if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) MoveCursor(-kBytesPerRow, shift);
      if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) MoveCursor(static_cast<long long>(kBytesPerRow) * page, shift);
      if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) MoveCursor(-static_cast<long long>(kBytesPerRow) * page, shift);
      if (ImGui::IsKeyPressed(ImGuiKey_Home)) SetCursor(io.KeyCtrl ? 0 : cursor_ - cursor_ % kBytesPerRow, shift);
      if (ImGui::IsKeyPressed(ImGuiKey_End)) SetCursor(io.KeyCtrl ? size_ - 1 : cursor_ - cursor_ % kBytesPerRow + kBytesPerRow - 1, shift);
      if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_A)) {
        anchor_ = 0;
        cursor_ = size_ - 1;
      }
      if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_C))
        ImGui::SetClipboardText(tester::BytesToHex(data_ + SelMin(), SelMax() - SelMin() + 1).c_str());
    }

    // ---- scroll to cursor / match (row height measured on the previous frame) ----
    if (scroll_target_ && row_h_ > 0.0f) {
      const float y = static_cast<float>(*scroll_target_ / kBytesPerRow) * row_h_;
      const float visible = ImGui::GetWindowHeight() - row_h_ * 2.0f;  // minus frozen header
      const float sy = ImGui::GetScrollY();
      if (scroll_center_)
        ImGui::SetScrollY(std::max(0.0f, y - visible * 0.5f));
      else if (y < sy)
        ImGui::SetScrollY(y);
      else if (y + row_h_ > sy + visible)
        ImGui::SetScrollY(y + row_h_ - visible);
      scroll_target_.reset();
    }

    const size_t lo = SelMin(), hi = SelMax();
    long long hovered = -1;
    long long hovered_row = -1;  // mouse over the Offset column
    const ImVec2 mouse = io.MousePos;
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(rows));
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const size_t base = static_cast<size_t>(row) * kBytesPerRow;
        ImGui::TableNextRow();

        // Offset column: click / drag selects whole rows
        ImGui::TableSetColumnIndex(0);
        {
          const ImVec2 p = ImGui::GetCursorScreenPos();
          const ImVec2 r0(p.x, p.y), r1(p.x + offset_w, p.y + line_h);
          const size_t row_last = std::min(base + kBytesPerRow - 1, size_ - 1);
          const bool row_selected = base <= hi && row_last >= lo;
          if (row_selected)
            dl->AddRectFilled(r0, r1, col_sel);
          if (mouse.x >= r0.x && mouse.x < r1.x && mouse.y >= r0.y && mouse.y < r1.y) {
            hovered_row = row;
            dl->AddRectFilled(r0, r1, col_hover);
          }
          const bool cursor_row = cursor_ >= base && cursor_ <= row_last;
          char s[20];
          snprintf(s, sizeof(s), "%08zX", base);
          dl->AddText(p, cursor_row || row_selected ? col_text : col_dim, s);
          ImGui::Dummy(ImVec2(offset_w, line_h));
        }

        // Hex column
        ImGui::TableSetColumnIndex(1);
        ImVec2 o = ImGui::GetCursorScreenPos();
        for (int i = 0; i < kBytesPerRow && base + i < size_; ++i) {
          const size_t off = base + i;
          const float x = o.x + i * cell_w + (i >= 8 ? gap : 0.0f);
          const ImVec2 r0(x - digit_w * 0.25f, o.y), r1(x + digit_w * 2.25f, o.y + line_h);
          bool cur_match = false;
          if (off >= lo && off <= hi)
            dl->AddRectFilled(r0, r1, col_sel);
          else if (IsMatch(off, &cur_match))
            dl->AddRectFilled(r0, r1, cur_match ? col_match_cur : col_match);
          if (mouse.x >= x - digit_w * 0.5f && mouse.x < x + digit_w * 2.5f && mouse.y >= o.y && mouse.y < o.y + line_h) {
            hovered = static_cast<long long>(off);
            dl->AddRectFilled(r0, r1, col_hover);
          }
          if (off == cursor_)
            dl->AddRect(r0, r1, col_cursor);
          const uint8_t b = data_[off];
          char s[3] = {kHexDigits[b >> 4], kHexDigits[b & 15], 0};
          dl->AddText(ImVec2(x, o.y), b == 0 ? col_dim : col_text, s);
        }
        ImGui::Dummy(ImVec2(hex_w, line_h));

        // ASCII column
        ImGui::TableSetColumnIndex(2);
        o = ImGui::GetCursorScreenPos();
        for (int i = 0; i < kBytesPerRow && base + i < size_; ++i) {
          const size_t off = base + i;
          const float x = o.x + i * ascii_cw;
          const ImVec2 r0(x, o.y), r1(x + ascii_cw, o.y + line_h);
          bool cur_match = false;
          if (off >= lo && off <= hi)
            dl->AddRectFilled(r0, r1, col_sel);
          else if (IsMatch(off, &cur_match))
            dl->AddRectFilled(r0, r1, cur_match ? col_match_cur : col_match);
          if (mouse.x >= r0.x && mouse.x < r1.x && mouse.y >= r0.y && mouse.y < r1.y) {
            hovered = static_cast<long long>(off);
            dl->AddRectFilled(r0, r1, col_hover);
          }
          if (off == cursor_)
            dl->AddRect(r0, r1, col_cursor);
          const uint8_t b = data_[off];
          const bool printable = b >= 0x20 && b < 0x7f;
          char s[2] = {printable ? static_cast<char>(b) : '.', 0};
          const float tw = ImGui::CalcTextSize(s).x;
          dl->AddText(ImVec2(x + (ascii_cw - tw) * 0.5f, o.y), printable ? col_text : col_dim, s);
        }
        ImGui::Dummy(ImVec2(ascii_w, line_h));
      }
    }
    if (clipper.ItemsHeight > 0.0f)
      row_h_ = clipper.ItemsHeight;

    // ---- mouse ----
    if (ImGui::IsWindowHovered() && hovered >= 0) {
      const size_t h = static_cast<size_t>(hovered);
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        cursor_ = h;
        if (!io.KeyShift)
          anchor_ = h;
        dragging_ = true;
        match_index_ = -1;
      }
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (h < SelMin() || h > SelMax())
          anchor_ = cursor_ = h;
        ImGui::OpenPopup("hexctx");
      }
    }
    if (ImGui::IsWindowHovered() && hovered_row >= 0) {
      const size_t r = static_cast<size_t>(hovered_row);
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        // Shift+click extends from the existing anchor row
        drag_row_origin_ = io.KeyShift ? anchor_ / kBytesPerRow : r;
        SelectRows(drag_row_origin_, r);
        dragging_rows_ = true;
      }
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (r * kBytesPerRow > SelMax() || std::min(r * kBytesPerRow + kBytesPerRow - 1, size_ - 1) < SelMin())
          SelectRows(r, r);
        ImGui::OpenPopup("hexctx");
      }
    }
    if (dragging_ || dragging_rows_) {
      if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        dragging_ = dragging_rows_ = false;
      } else {
        if (dragging_rows_) {
          // follow the mouse row, whichever column it is over
          long long r = hovered_row >= 0 ? hovered_row : (hovered >= 0 ? hovered / kBytesPerRow : -1);
          if (r >= 0)
            SelectRows(drag_row_origin_, static_cast<size_t>(r));
        } else if (hovered >= 0) {
          cursor_ = static_cast<size_t>(hovered);
        }
        // auto-scroll while dragging past the edges
        const float top = ImGui::GetWindowPos().y + row_h_, bottom = ImGui::GetWindowPos().y + ImGui::GetWindowHeight();
        if (mouse.y < top)
          ImGui::SetScrollY(ImGui::GetScrollY() - row_h_);
        else if (mouse.y > bottom)
          ImGui::SetScrollY(ImGui::GetScrollY() + row_h_);
      }
    }
    if (ImGui::BeginPopup("hexctx")) {
      DrawContextMenu();
      ImGui::EndPopup();
    }
    ImGui::EndTable();
  }
  DrawStatus();
  ImGui::PopID();
}
