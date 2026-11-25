#pragma once
// Hex viewer: Offset | Hex | ASCII columns, whole buffer (virtualized), mouse/keyboard
// selection, hex/text search with match highlighting, go-to-offset, copy, value inspector.
// The viewer does not own the bytes: the caller keeps them alive while they are shown.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

class HexView {
 public:
  void SetData(const uint8_t* data, size_t size);
  // Fills the available content region.
  void Draw(const char* id);

 private:
  size_t SelMin() const { return anchor_ < cursor_ ? anchor_ : cursor_; }
  size_t SelMax() const { return anchor_ < cursor_ ? cursor_ : anchor_; }
  void UpdateSearch();
  void JumpToMatch(int index);
  void FindNext(bool forward);
  void MoveCursor(long long delta, bool extend);
  void SetCursor(size_t offset, bool extend);
  void DrawToolbar();
  void DrawStatus();
  void DrawContextMenu();
  bool IsMatch(size_t offset, bool* current) const;

  const uint8_t* data_ = nullptr;
  size_t size_ = 0;
  size_t cursor_ = 0;
  size_t anchor_ = 0;
  bool dragging_ = false;
  bool dragging_rows_ = false;  // drag started on the Offset column: select whole rows
  size_t drag_row_origin_ = 0;
  void SelectRows(size_t from_row, size_t to_row);

  std::string search_;
  int search_mode_ = 0;  // 0 = hex bytes, 1 = text
  bool ignore_case_ = false;
  std::string search_key_;  // inputs the current matches were computed for
  std::vector<size_t> matches_;
  size_t match_len_ = 0;
  int match_index_ = -1;
  std::string search_error_;
  bool focus_search_ = false;

  std::string goto_;
  std::optional<size_t> scroll_target_;
  bool scroll_center_ = false;
  float row_h_ = 0.0f;
};
