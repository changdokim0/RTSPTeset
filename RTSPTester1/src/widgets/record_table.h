#pragma once
// Virtualized table of FrameRecords with filtering, range selection, keyboard
// navigation and TSV copy. Works for hundreds of thousands of rows.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "tester/frame_record.h"

class RecordTable {
 public:
  struct Filter {
    bool video = true;
    bool audio = true;
    bool meta = true;
    bool other = true;
    bool key_frames_only = false;
    bool operator==(const Filter&) const = default;
  };

  // Call when the underlying record list was replaced.
  void Reset();
  // Draws filter controls + table. Returns true when the selected record changed.
  bool Draw(const char* id, const std::vector<tester::FrameRecord>& records, float height = 0.0f);

  std::optional<size_t> Selected() const { return selected_; }
  // Selects `record` (index into records) and scrolls it into view.
  void Select(size_t record);

  // Selected range as TSV (with header).
  std::string SelectionAsTsv(const std::vector<tester::FrameRecord>& records) const;
  static std::string AllAsTsv(const std::vector<tester::FrameRecord>& records);

 private:
  void Rebuild(const std::vector<tester::FrameRecord>& records);
  bool Passes(const tester::FrameRecord& r) const;

  Filter filter_;
  Filter built_filter_;
  const void* built_for_ = nullptr;
  size_t built_size_ = SIZE_MAX;
  std::vector<size_t> visible_;  // record indices after filtering
  std::vector<int64_t> delta_;   // per record: ms since previous record of the same kind
  std::optional<size_t> selected_;  // record index
  std::optional<size_t> anchor_;    // record index (range start)
  bool scroll_to_selected_ = false;
};
