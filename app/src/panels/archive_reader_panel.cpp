#include "panels/archive_reader_panel.h"

#include <algorithm>
#include <optional>

#include "imgui.h"
#include "tester/time_util.h"
#include "widgets/analysis_view.h"
#include "widgets/ui_util.h"

namespace {
const wchar_t kArchiveFilter[] = L"Archive files (*.dat;*.dat2)\0*.dat;*.dat2\0All files (*.*)\0*.*\0";
constexpr size_t kMaxHistory = 50;
const char* MediaProfileName(int p) {
  switch (p) {
    case 1: return "Primary";
    case 2: return "Secondary";
    case 3: return "Tertiary";
    default: return "Auto";
  }
}
}  // namespace

void ArchiveReaderPanel::Run(AppContext& ctx, Op op) {
  if (task_.Busy())
    return;
  tester::ReaderConfig cfg;
  cfg.base_directory = ctx.settings.archive.base_directory;
  cfg.drives = ctx.settings.archive.drives;
  cfg.channel_id = ctx.settings.archive.channel_id;
  cfg.profile = ctx.settings.archive.profile;
  const std::string key = cfg.base_directory + "|" + tester::JoinList(cfg.drives) + "|" + cfg.channel_id + "|" + std::to_string(cfg.profile);
  if (!session_ || key != session_key_) {
    session_ = std::make_shared<tester::ArchiveReaderSession>(cfg);  // config changed -> fresh ReaderWorker
    session_key_ = key;
  }
  ctx.SaveSettings();
  auto session = session_;
  task_.Start([session, op = std::move(op)]() {
    // The session already converts archive_manager exceptions into results; this is a last guard so
    // nothing is rethrown on the UI thread by future::get().
    try {
      return op(*session);
    } catch (const std::exception& e) {
      tester::ReadResult r;
      r.operation = "(operation)";
      r.exception = e.what();
      r.message = std::string("EXCEPTION - ") + e.what();
      return r;
    }
  });
}

ArchiveReaderPanel::Op ArchiveReaderPanel::AtSharedPosition(AppContext& ctx, bool seek_next, Op read) {
  // The timeline moved since this panel's reader was positioned (or it has none): position it at the
  // timeline first, in the same call, so reads continue from what the picture shows.
  const bool moved = ctx.playback.CursorVersion() != reader_version_;
  const uint64_t t = ctx.playback.CursorMs();
  if (t == 0 || (!moved && session_ && session_->HasReader()))
    return read;
  return [t, seek_next, read = std::move(read)](tester::ArchiveReaderSession& s) {
    tester::ReadResult seek = s.Seek(t, seek_next);
    if (!seek.ok) {
      seek.operation = "(timeline position) " + seek.operation;
      return seek;
    }
    tester::ReadResult r = read(s);
    r.operation = "Seek " + std::string(seek_next ? "Next" : "Prev") + " (timeline) + " + r.operation;
    return r;
  };
}

void ArchiveReaderPanel::Draw(AppContext& ctx) {
  if (!initialized_) {
    drives_text_ = tester::JoinList(ctx.settings.archive.drives);
    if (ctx.settings.archive.profile < 0 || ctx.settings.archive.profile > 3)
      ctx.settings.archive.profile = 1;  // Primary
    initialized_ = true;
  }
  {
    // The timeline / player under the Frame Preview follows this panel's configuration.
    tester::ReaderConfig cfg;
    cfg.base_directory = ctx.settings.archive.base_directory;
    cfg.drives = ctx.settings.archive.drives;
    cfg.channel_id = ctx.settings.archive.channel_id;
    cfg.profile = ctx.settings.archive.profile;
    ctx.playback.Sync(cfg, ctx.settings.archive.hw_decode, ctx.device);
    // Shared position: 'Time' follows the timeline / playback position (also while this panel is
    // hidden), except while it is being edited.
    if (ctx.playback.CursorVersion() != cursor_version_ && !time_editing_) {
      cursor_version_ = ctx.playback.CursorVersion();
      if (ctx.playback.CursorMs() != 0)
        ctx.settings.archive.seek_time = std::to_string(ctx.playback.CursorMs());
    }
  }
  if (auto r = task_.TakeIfReady()) {
    Entry e;
    tester::AnalysisOptions opt;
    opt.gap_threshold_ms = ctx.settings.archive.gap_threshold_ms;
    e.report = tester::Analyze(r->records, opt);
    e.result = std::move(*r);
    e.prefix = e.result.decode_prefix.size();
    e.decode_records = e.result.decode_prefix;
    e.decode_records.insert(e.decode_records.end(), e.result.records.begin(), e.result.records.end());
    history_.push_front(std::move(e));
    if (history_.size() > kMaxHistory)
      history_.pop_back();
    selected_entry_ = 0;
    table_.Reset();

    // Navigation calls update the preview right away: Seek+Read shows the first video frame
    // (the new position), GetNextData / GetPrevData / GetStreamGop / GetStreamChunk the last one.
    const Entry& top = history_.front();
    const auto& recs = top.result.records;
    const bool show_first = top.result.operation.rfind("Seek+Read", 0) == 0;
    std::optional<size_t> row;
    for (size_t i = 0; i < recs.size(); ++i) {
      const size_t k = show_first ? i : recs.size() - 1 - i;
      if (recs[k].IsVideo()) {
        row = k;
        break;
      }
    }
    if (row)
      ShowRow(ctx, top, *row);
    // This panel's reader and the shared position now agree (ShowRow moved the timeline to it).
    reader_version_ = ctx.playback.CursorVersion();
  }

  if (!ImGui::Begin(Name(), &visible)) {
    ImGui::End();
    return;
  }
  const bool busy = task_.Busy();
  DrawConfig(ctx, busy);
  DrawOperations(ctx, busy);
  ImGui::Separator();

  // History (left) | selected result (right)
  if (ImGui::BeginTable("reader_split", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV, ImVec2(0, 0))) {
    ImGui::TableSetupColumn("History", ImGuiTableColumnFlags_WidthStretch, 0.32f);
    ImGui::TableSetupColumn("Result", ImGuiTableColumnFlags_WidthStretch, 0.68f);
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::BeginChild("history_child");
    DrawHistory();
    ImGui::EndChild();
    ImGui::TableSetColumnIndex(1);
    ImGui::BeginChild("result_child");
    DrawResult(ctx);
    ImGui::EndChild();
    ImGui::EndTable();
  }
  ImGui::End();
}

void ArchiveReaderPanel::DrawConfig(AppContext& ctx, bool busy) {
  auto& a = ctx.settings.archive;
  if (!ImGui::CollapsingHeader("Reader configuration (ArchiveManager)", ImGuiTreeNodeFlags_DefaultOpen))
    return;
  ui::DisabledScope d(busy);
  ImGui::SetNextItemWidth(-160);
  ImGui::InputTextWithHint("Base directory", "/Hanwha Vision/BLAZE server/Archive/<server>/<...>", &a.base_directory);
  ui::HelpMarker("ArchiveManager::SetSavePath(). Archive files are searched under <drive><base directory>.\n"
                 "Reads go through ArchiveManager::getInstance(), the same API the server uses.");
  ImGui::SetNextItemWidth(200);
  if (ImGui::InputTextWithHint("Drives", "E:,F:", &drives_text_))
    a.drives = tester::SplitList(drives_text_);
  ImGui::SameLine();
  if (ImGui::SmallButton("Detect")) {
    a.drives = tester::DetectArchiveDrives();
    drives_text_ = tester::JoinList(a.drives);
  }
  ImGui::SetItemTooltip("All local fixed drives except the system drive (removable and network drives are skipped)");
  ui::HelpMarker("ArchiveManager::AddDevice() per drive. Read-only use: no recording session is created, so nothing is written or deleted.\n"
                 "Detected from this PC at every start (local fixed drives except the system drive); not saved. Edits apply until the tester is closed.");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(320);
  ImGui::InputTextWithHint("Channel / session id", "uuid", &a.channel_id);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(110);
  // MediaProfile values 0..3. 'Auto' stays selectable: the archive_manager reader does not resolve it to
  // a recording profile (it looks for *_auto.dat), and the tester must show that, not hide it.
  const char* profiles[] = {"Auto", "Primary", "Secondary", "Tertiary"};
  int prof = std::clamp(a.profile, 0, 3);
  if (ImGui::Combo("Profile##reader", &prof, profiles, 4))
    a.profile = prof;
  ui::HelpMarker("Selects which recording files are read: *_primary.dat, *_secondary.dat or *_tertiary.dat.\n"
                 "Auto: the reader searches for *_auto.dat, which the recorder never writes (archive_manager does not resolve Auto).");
}

void ArchiveReaderPanel::DrawOperations(AppContext& ctx, bool busy) {
  if (!ImGui::CollapsingHeader("ArchiveManager API", ImGuiTreeNodeFlags_DefaultOpen))
    return;
  auto& a = ctx.settings.archive;
  ui::DisabledScope d(busy);
  const char* types[] = {"All", "Video", "Audio", "Meta"};

  // ---- timeline (Frame Preview) ----
  if (ImGui::Button("Timeline 갱신")) {
    ctx.SaveSettings();
    ctx.playback.RefreshTimeline();
  }
  ImGui::SetItemTooltip("Finds the oldest and newest recording file of this channel on all drives and sets the timeline\n"
                        "under the Frame Preview picture to that range (end = last recorded GOP).");
  ImGui::SameLine();
  ImGui::TextDisabled("timeline + playback controls are under the Frame Preview picture");

  // ---- position (shared with the timeline, see Draw) ----
  auto time = ui::TimeInput("Time", a.seek_time, 260.0f, &time_editing_);
  ImGui::SameLine();
  if (ImGui::SmallButton("Now"))
    a.seek_time = std::to_string(tester::NowEpochMs());
  {
    ui::DisabledScope no_time(!time);
    const uint64_t t = time.value_or(0);
    if (ImGui::Button("Seek Next"))
      Run(ctx, [t](auto& s) { return s.Seek(t, true); });
    ImGui::SameLine();
    if (ImGui::Button("Seek Prev"))
      Run(ctx, [t](auto& s) { return s.Seek(t, false); });
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    ImGui::InputInt("frames", &read_frames_, 0);
    read_frames_ = std::max(1, read_frames_);
    ImGui::SameLine();
    const size_t n = static_cast<size_t>(read_frames_);
    if (ImGui::Button("Seek+Read Next"))
      Run(ctx, [t, n](auto& s) { return s.SeekAndRead(t, true, n); });
    ImGui::SameLine();
    if (ImGui::Button("Seek+Read Prev"))
      Run(ctx, [t, n](auto& s) { return s.SeekAndRead(t, false, n); });
    ui::HelpMarker("Seek, then call GetNextData until N video frames are read. The result is checked (timestamps, gaps, GOPs).");
  }

  // ---- reads from the current position ----
  ImGui::SetNextItemWidth(90);
  ImGui::Combo("##nexttype", &next_type_, types, 4);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(80);
  ImGui::InputInt("calls", &next_calls_, 0);
  next_calls_ = std::clamp(next_calls_, 1, 100000);
  ImGui::SameLine();
  // Reads from the current position. When the timeline moved, the reader is first sought there.
  if (ImGui::Button("GetNextData"))
    Run(ctx, AtSharedPosition(ctx, true, [type = static_cast<tester::ReadDataType>(next_type_), c = next_calls_](auto& s) { return s.GetNext(type, c); }));
  ImGui::SameLine();
  if (ImGui::Button("GetPrevData"))
    Run(ctx, AtSharedPosition(ctx, false, [type = static_cast<tester::ReadDataType>(next_type_)](auto& s) { return s.GetPrev(type); }));
  ui::HelpMarker("GetPrevData: video is returned one GOP at a time.");
  ImGui::SameLine();
  ImGui::TextDisabled("|");
  ImGui::SameLine();
  if (ImGui::Button("GetStreamGop Full"))
    Run(ctx, AtSharedPosition(ctx, false, [](auto& s) { return s.GetGop(false); }));
  ImGui::SameLine();
  if (ImGui::Button("GetStreamGop Target"))
    Run(ctx, AtSharedPosition(ctx, false, [](auto& s) { return s.GetGop(true); }));
  ImGui::SameLine();
  if (ImGui::Button("GetStreamChunk Full"))
    Run(ctx, AtSharedPosition(ctx, false, [](auto& s) { return s.GetChunk(false); }));
  ImGui::SameLine();
  if (ImGui::Button("GetStreamChunk Target"))
    Run(ctx, AtSharedPosition(ctx, false, [](auto& s) { return s.GetChunk(true); }));
  ui::HelpMarker("These read from the reader's current position. If the timeline moved since then, the reader is first\n"
                 "sought to the timeline position (GetNextData: Seek Next, the others: Seek Prev), in the same call.");

  // ---- time range ----
  auto b = ui::TimeInput("Begin", begin_time_, 200.0f);
  auto e = ui::TimeInput("End", end_time_, 200.0f);
  {
    ui::DisabledScope no_range(!b || !e);
    const uint64_t bb = b.value_or(0), ee = e.value_or(0);
    if (ImGui::Button("GetRecordTime"))
      Run(ctx, [bb, ee](auto& s) { return s.RecordTime(bb, ee); });
    ImGui::SameLine();
    if (ImGui::Button("GetArchiveSize"))
      Run(ctx, [bb, ee](auto& s) { return s.ArchiveSize(bb, ee); });
    ui::HelpMarker("GetRecordTime: recorded ranges per profile/drive.\nGetArchiveSize: bytes and recorded time of the selected profile in [Begin, End].");
  }

  if (ImGui::TreeNode("Low level (no ArchiveManager equivalent)")) {
    {
      ui::DisabledScope no_time(!time);
      const uint64_t t = time.value_or(0);
      if (ImGui::Button("Nearest files Prev"))
        Run(ctx, [t, inc = include_current_](auto& s) { return s.NearestFiles(t, false, inc); });
      ImGui::SameLine();
      if (ImGui::Button("Nearest files Next"))
        Run(ctx, [t, inc = include_current_](auto& s) { return s.NearestFiles(t, true, inc); });
      ImGui::SameLine();
      ImGui::Checkbox("include current file", &include_current_);
      ui::HelpMarker("FileSearcher::GetNearestFileNames() on every drive.");
    }
    if (ImGui::Button("Browse...")) {
      std::string p = ui::OpenFileDialog(kArchiveFilter, a.last_open_dir);
      if (!p.empty())
        open_path_ = p;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-200);
    ImGui::InputTextWithHint("##openpath", "open a specific .dat file with ReaderObject (then GetNextData / GetStreamGop)", &open_path_);
    ImGui::SameLine();
    {
      ui::DisabledScope no_path(open_path_.empty());
      if (ImGui::Button("OpenFile at Time")) {
        uint64_t t = time.value_or(0);
        Run(ctx, [p = open_path_, t](auto& s) { return s.OpenFile(p, t); });
      }
    }
    ImGui::TreePop();
  }
  if (busy)
    ImGui::TextColored(ui::ColorWarn(), "running...");
}

void ArchiveReaderPanel::DrawHistory() {
  if (ImGui::SmallButton("Clear history")) {
    history_.clear();
    selected_entry_ = -1;
    table_.Reset();
  }
  for (int i = 0; i < static_cast<int>(history_.size()); ++i) {
    const auto& r = history_[static_cast<size_t>(i)].result;
    ImGui::PushID(i);
    ImGui::PushStyleColor(ImGuiCol_Text, r.ok ? ui::ColorOk() : ui::ColorError());
    char label[512];
    snprintf(label, sizeof(label), "%s  %s (%.1f ms)", !r.exception.empty() ? "EXCEPTION" : r.ok ? "OK" : "FAIL", r.operation.c_str(), r.elapsed_ms);
    if (ImGui::Selectable(label, selected_entry_ == i)) {
      selected_entry_ = i;
      table_.Reset();
    }
    ImGui::PopStyleColor();
    ImGui::PopID();
  }
}

void ArchiveReaderPanel::DrawResult(AppContext& ctx) {
  if (selected_entry_ < 0 || selected_entry_ >= static_cast<int>(history_.size())) {
    ImGui::TextDisabled("Run an operation to see its result.");
    return;
  }
  const Entry& e = history_[static_cast<size_t>(selected_entry_)];
  const auto& r = e.result;
  ui::StatusText(r.ok, r.operation + " -> " + r.message);
  ImGui::TextDisabled("elapsed %.1f ms | position %llu (%s) | file %s", r.elapsed_ms, static_cast<unsigned long long>(r.position_ms),
                      r.position_ms ? tester::FormatLocal(r.position_ms).c_str() : "-", r.current_file.empty() ? "-" : r.current_file.c_str());
  if (!r.hint.empty())
    ImGui::TextColored(r.ok ? ui::ColorDim() : ui::ColorWarn(), "%s", r.hint.c_str());
  if (r.suggest_prev_ms || r.suggest_next_ms) {
    auto& a = ctx.settings.archive;
    const size_t n = static_cast<size_t>(read_frames_);
    const int profile = r.suggest_profile;  // non-zero: the suggestion needs a different profile (e.g. Auto -> Primary)
    auto jump = [&](const char* label, uint64_t t) {
      char text[200];
      if (profile)
        snprintf(text, sizeof(text), "Use %s + %s: %s (Seek+Read)", MediaProfileName(profile), label, tester::FormatLocal(t).c_str());
      else
        snprintf(text, sizeof(text), "%s: %s (Seek+Read)", label, tester::FormatLocal(t).c_str());
      if (ImGui::Button(text) && !task_.Busy()) {
        if (profile)
          a.profile = profile;  // Run() picks the new profile up from the settings
        a.seek_time = std::to_string(t);
        Run(ctx, [t, n](auto& s) { return s.SeekAndRead(t, true, n); });
      }
    };
    if (r.suggest_prev_ms)
      jump("Nearest recording before", r.suggest_prev_ms);
    if (r.suggest_prev_ms && r.suggest_next_ms)
      ImGui::SameLine();
    if (r.suggest_next_ms)
      jump("Nearest recording after", r.suggest_next_ms);
  }
  if (r.chunk_begin_ms || r.chunk_end_ms)
    ImGui::TextDisabled("chunk %llu ~ %llu (%s ~ %s)", static_cast<unsigned long long>(r.chunk_begin_ms),
                        static_cast<unsigned long long>(r.chunk_end_ms), tester::FormatLocal(r.chunk_begin_ms).c_str(),
                        tester::FormatLocal(r.chunk_end_ms).c_str());

  if (ImGui::BeginTabBar("result_tabs")) {
    char label[64];
    snprintf(label, sizeof(label), "Records (%zu)###rec", r.records.size());
    if (ImGui::BeginTabItem(label)) {
      if (e.prefix > 0)
        ImGui::TextDisabled("(starts with a P-frame: %zu earlier frame(s) from its I-frame were fetched separately for the preview)", e.prefix);
      if (table_.Draw("reader_records", r.records)) {
        if (auto sel = table_.Selected()) {
          ctx.preview.Show(Name(), e.decode_records, e.prefix + *sel);
          ctx.playback.SetCursor(r.records[*sel].timestamp_ms);
        }
      }
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Checks")) {
      if (auto idx = DrawAnalysis(e.report))
        ShowRow(ctx, e, *idx);
      ImGui::EndTabItem();
    }
    snprintf(label, sizeof(label), "Files (%zu)###files", r.files.size());
    if (ImGui::BeginTabItem(label)) {
      if (ImGui::BeginTable("files", 5, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersOuter)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Drive");
        ImGui::TableSetupColumn("Profile");
        ImGui::TableSetupColumn("Name");
        ImGui::TableSetupColumn("Time");
        ImGui::TableSetupColumn("Path");
        ImGui::TableHeadersRow();
        for (const auto& f : r.files) {
          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(0);
          ImGui::TextUnformatted(f.drive.c_str());
          ImGui::TableSetColumnIndex(1);
          ImGui::TextUnformatted(f.profile.c_str());
          ImGui::TableSetColumnIndex(2);
          ImGui::TextUnformatted(f.name.c_str());
          ImGui::TableSetColumnIndex(3);
          if (f.timestamp_ms)
            ImGui::Text("%llu (%s)", static_cast<unsigned long long>(f.timestamp_ms), tester::FormatLocal(f.timestamp_ms).c_str());
          ImGui::TableSetColumnIndex(4);
          ImGui::TextUnformatted(f.path.c_str());
        }
        ImGui::EndTable();
      }
      ImGui::EndTabItem();
    }
    snprintf(label, sizeof(label), "Time ranges (%zu)###ranges", r.ranges.size());
    if (ImGui::BeginTabItem(label)) {
      if (ImGui::BeginTable("ranges", 5, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersOuter)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Drive");
        ImGui::TableSetupColumn("Profile");
        ImGui::TableSetupColumn("Begin");
        ImGui::TableSetupColumn("End");
        ImGui::TableSetupColumn("Duration s");
        ImGui::TableHeadersRow();
        for (const auto& t : r.ranges) {
          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(0);
          ImGui::TextUnformatted(t.drive.c_str());
          ImGui::TableSetColumnIndex(1);
          ImGui::TextUnformatted(t.profile.c_str());
          ImGui::TableSetColumnIndex(2);
          ImGui::Text("%llu (%s)", static_cast<unsigned long long>(t.begin_ms), tester::FormatLocal(t.begin_ms).c_str());
          ImGui::TableSetColumnIndex(3);
          ImGui::Text("%llu (%s)", static_cast<unsigned long long>(t.end_ms), tester::FormatLocal(t.end_ms).c_str());
          ImGui::TableSetColumnIndex(4);
          ImGui::Text("%.3f", t.end_ms >= t.begin_ms ? (t.end_ms - t.begin_ms) / 1000.0 : -1.0);
        }
        ImGui::EndTable();
      }
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
}

void ArchiveReaderPanel::ShowRow(AppContext& ctx, const Entry& e, size_t row) {
  if (row >= e.result.records.size())
    return;
  table_.Select(row);
  ctx.preview.Show(Name(), e.decode_records, e.prefix + row);
  // Same channel as the timeline: move its marker / play position to the shown record.
  ctx.playback.SetCursor(e.result.records[row].timestamp_ms);
}
