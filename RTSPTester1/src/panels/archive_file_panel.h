#pragma once
#include <memory>
#include <string>

#include "app_context.h"
#include "async_task.h"
#include "tester/archive_analysis.h"
#include "tester/archive_file.h"
#include "widgets/record_table.h"

// Opens one archive file, lists every packet, previews frames and runs file checks.
class ArchiveFilePanel : public Panel {
 public:
  const char* Name() const override { return "Archive File"; }
  void Draw(AppContext& ctx) override;
  // Used by the File menu.
  void RequestOpenDialog() { open_dialog_requested_ = true; }

 private:
  struct LoadOutput {
    std::shared_ptr<tester::ArchiveFile> file;
    tester::FileLoadResult result;
  };

  void StartLoad(AppContext& ctx, const std::string& path);
  void DrawAnalysisWindow(AppContext& ctx);
  void SelectRecord(AppContext& ctx, size_t index);

  std::shared_ptr<tester::ArchiveFile> file_ = std::make_shared<tester::ArchiveFile>();
  AsyncTask<LoadOutput> load_task_;
  tester::FileLoadResult last_result_;
  tester::AnalysisReport report_;
  RecordTable table_;
  std::string path_;
  std::string goto_time_;
  bool open_dialog_requested_ = false;
  bool initialized_ = false;
  bool show_analysis_ = true;
  int file_profile_ = 1;  // ReaderObject profile for direct file loads (not shared with the reader panel)
};
