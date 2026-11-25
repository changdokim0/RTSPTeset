#pragma once
#include <deque>
#include <functional>
#include <memory>
#include <string>

#include "app_context.h"
#include "async_task.h"
#include "tester/archive_analysis.h"
#include "tester/archive_reader_session.h"
#include "widgets/record_table.h"

// Exercises ReaderWorker calls (Seek / GetNextData / GetStreamGop / file search ...)
// step by step and keeps a history of every call and its result.
class ArchiveReaderPanel : public Panel {
 public:
  const char* Name() const override { return "Archive Reader"; }
  void Draw(AppContext& ctx) override;

 private:
  struct Entry {
    tester::ReadResult result;
    tester::AnalysisReport report;
    // result.decode_prefix + result.records: what the preview decodes from, so a P-frame whose
    // I-frame was not part of the result can still be shown. Table row i is decode_records[prefix + i].
    std::vector<tester::FrameRecord> decode_records;
    size_t prefix = 0;
  };
  // Shows table row `row` of `e` in the Frame Preview (and selects it in the table).
  void ShowRow(AppContext& ctx, const Entry& e, size_t row);
  using Op = std::function<tester::ReadResult(tester::ArchiveReaderSession&)>;

  void Run(AppContext& ctx, Op op);
  // Wraps a read-from-current-position call: Seek to the timeline position first when it moved.
  Op AtSharedPosition(AppContext& ctx, bool seek_next, Op read);
  void DrawConfig(AppContext& ctx, bool busy);
  void DrawOperations(AppContext& ctx, bool busy);
  void DrawHistory();
  void DrawResult(AppContext& ctx);

  std::shared_ptr<tester::ArchiveReaderSession> session_;
  std::string session_key_;  // config used to build session_
  AsyncTask<tester::ReadResult> task_;
  std::deque<Entry> history_;  // newest first
  int selected_entry_ = -1;
  RecordTable table_;

  std::string drives_text_;
  std::string begin_time_, end_time_;
  std::string open_path_;
  int next_type_ = 0;
  int next_calls_ = 1;
  int read_frames_ = 300;
  bool include_current_ = true;
  bool initialized_ = false;
  uint64_t cursor_version_ = 0;  // last timeline position copied into the Time field
  uint64_t reader_version_ = 0;  // timeline position version this panel's reader was positioned at
  bool time_editing_ = false;
};
