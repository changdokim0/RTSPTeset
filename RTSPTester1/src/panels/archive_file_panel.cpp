#include "panels/archive_file_panel.h"

#include <filesystem>
#include <fstream>

#include "imgui.h"
#include "tester/time_util.h"
#include "widgets/analysis_view.h"
#include "widgets/ui_util.h"

namespace {
const wchar_t kArchiveFilter[] = L"Archive files (*.dat;*.dat2)\0*.dat;*.dat2\0All files (*.*)\0*.*\0";
const wchar_t kCsvFilter[] = L"TSV/CSV (*.tsv;*.csv)\0*.tsv;*.csv\0All files (*.*)\0*.*\0";
}  // namespace

void ArchiveFilePanel::StartLoad(AppContext& ctx, const std::string& path) {
  if (path.empty() || load_task_.Busy())
    return;
  path_ = path;
  ctx.settings.archive.last_file = path;
  ctx.settings.archive.last_open_dir = tester::WideToUtf8(std::filesystem::path(tester::Utf8ToWide(path)).parent_path().wstring());
  ctx.SaveSettings();
  const int profile = ctx.settings.archive.profile;
  const uint64_t max_records = ctx.settings.archive.max_records;
  load_task_.Start([path, profile, max_records]() {
    LoadOutput out;
    out.file = std::make_shared<tester::ArchiveFile>();
    out.result = out.file->Load(path, profile, max_records);
    return out;
  });
}

void ArchiveFilePanel::SelectRecord(AppContext& ctx, size_t index) {
  table_.Select(index);
  ctx.preview.Show(Name(), file_->Records(), index, ctx.settings.archive.hw_decode);
}

void ArchiveFilePanel::Draw(AppContext& ctx) {
  if (!initialized_) {
    path_ = ctx.settings.archive.last_file;
    initialized_ = true;
  }
  if (auto out = load_task_.TakeIfReady()) {
    last_result_ = out->result;
    file_ = out->file;
    table_.Reset();
    tester::AnalysisOptions opt;
    opt.gap_threshold_ms = ctx.settings.archive.gap_threshold_ms;
    report_ = tester::Analyze(file_->Records(), opt);
  }
  if (open_dialog_requested_) {
    open_dialog_requested_ = false;
    std::string p = ui::OpenFileDialog(kArchiveFilter, ctx.settings.archive.last_open_dir);
    if (!p.empty())
      StartLoad(ctx, p);
  }

  if (ImGui::Begin(Name(), &visible)) {
    const bool busy = load_task_.Busy();
    {
      ui::DisabledScope d(busy);
      if (ImGui::Button("Open..."))
        open_dialog_requested_ = true;
      ImGui::SameLine();
      ImGui::SetNextItemWidth(-260);
      if (ImGui::InputTextWithHint("##path", "archive file path (.dat / .dat2)", &path_, ImGuiInputTextFlags_EnterReturnsTrue))
        StartLoad(ctx, path_);
      ImGui::SameLine();
      if (ImGui::Button("Load"))
        StartLoad(ctx, path_);
      ImGui::SameLine();
      ImGui::SetNextItemWidth(110);
      const char* profiles[] = {"Auto", "Primary", "Secondary", "Tertiary"};
      int prof = std::clamp(ctx.settings.archive.profile, 0, 3);
      if (ImGui::Combo("Profile", &prof, profiles, 4))
        ctx.settings.archive.profile = prof;
    }

    if (busy) {
      ImGui::TextColored(ui::ColorWarn(), "Loading %s ...", path_.c_str());
    } else if (!last_result_.message.empty()) {
      ui::StatusText(last_result_.ok, last_result_.message);
      if (last_result_.ok) {
        ImGui::SameLine();
        ImGui::TextDisabled("| %.1f ms | %.2f MB", last_result_.elapsed_ms, last_result_.file_size / (1024.0 * 1024.0));
      }
    }

    // Go-to time + export
    if (auto t = ui::TimeInput("Go to time", goto_time_, 200.0f); t && !file_->Empty()) {
      ImGui::SameLine();
      if (ImGui::Button("Go")) {
        if (auto idx = file_->FindNearest(*t))
          SelectRecord(ctx, *idx);
      }
    }
    ImGui::SameLine();
    ImGui::Checkbox("HW decode", &ctx.settings.archive.hw_decode);
    ImGui::SameLine();
    {
      ui::DisabledScope d(file_->Empty());
      if (ImGui::Button("Export TSV...")) {
        std::string p = ui::SaveFileDialog(kCsvFilter, L"tsv", ctx.settings.archive.last_open_dir);
        if (!p.empty()) {
          std::ofstream os(std::filesystem::path(tester::Utf8ToWide(p)), std::ios::binary);
          os << RecordTable::AllAsTsv(file_->Records());
        }
      }
    }

    ImGui::Separator();
    if (table_.Draw("file_records", file_->Records())) {
      if (auto sel = table_.Selected())
        ctx.preview.Show(Name(), file_->Records(), *sel, ctx.settings.archive.hw_decode);
    }
  }
  ImGui::End();

  if (show_analysis_)
    DrawAnalysisWindow(ctx);
}

void ArchiveFilePanel::DrawAnalysisWindow(AppContext& ctx) {
  if (!ImGui::Begin("File Analysis", &show_analysis_)) {
    ImGui::End();
    return;
  }
  ImGui::SetNextItemWidth(120);
  int gap = static_cast<int>(ctx.settings.archive.gap_threshold_ms);
  if (ImGui::InputInt("Gap threshold (ms)", &gap, 100, 1000))
    ctx.settings.archive.gap_threshold_ms = static_cast<uint64_t>(std::max(1, gap));
  ImGui::SameLine();
  if (ImGui::Button("Re-run checks")) {
    tester::AnalysisOptions opt;
    opt.gap_threshold_ms = ctx.settings.archive.gap_threshold_ms;
    report_ = tester::Analyze(file_->Records(), opt);
  }
  ImGui::Separator();
  if (auto idx = DrawAnalysis(report_))
    SelectRecord(ctx, *idx);
  ImGui::End();
}
