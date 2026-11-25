#include "panels/rtsp_panel.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

#include "imgui.h"
#include "tester/rtsp_session_builder.h"
#include "tester/time_util.h"
#include "widgets/ui_util.h"

namespace {
const wchar_t kCsvFilter[] = L"CSV (*.csv;*.txt)\0*.csv;*.txt\0All files (*.*)\0*.*\0";
}  // namespace

RtspPanel::RtspPanel() : test_(std::make_shared<tester::RtspLoadTest>()) {}

RtspPanel::~RtspPanel() = default;  // stop_task_ waits, then test_ destructor stops sessions

void RtspPanel::Start(AppContext& ctx) {
  auto& s = ctx.settings.rtsp;
  const std::string password = tester::ReadPasswordFromEnv(s.password_env);
  std::vector<tester::RtspSessionConfig> sessions;
  if (mode_ == 0) {
    sessions = tester::BuildTemplateSessions(s, password);
  } else {
    std::ifstream in(std::filesystem::path(tester::Utf8ToWide(s.csv_path)));
    if (!in) {
      message_ = "cannot open CSV: " + s.csv_path;
      message_ok_ = false;
      return;
    }
    sessions = tester::BuildCsvSessions(s, tester::ParseHostCsv(in), password);
  }
  if (sessions.empty()) {
    message_ = "no sessions to start";
    message_ok_ = false;
    return;
  }
  ctx.SaveSettings();
  test_->Start(sessions);
  message_ = "started " + std::to_string(sessions.size()) + " session(s)";
  message_ok_ = true;
}

void RtspPanel::Draw(AppContext& ctx) {
  if (stop_task_.TakeIfReady()) {
    message_ = "all sessions closed";
    message_ok_ = true;
  }
  if (!ImGui::Begin(Name(), &visible)) {
    ImGui::End();
    return;
  }
  auto& s = ctx.settings.rtsp;
  const bool stopping = stop_task_.Busy();
  const bool running = !stopping && test_->Running();  // never touch test_ while Stop() runs on the worker

  {
    ui::DisabledScope d(running || stopping);
    ImGui::RadioButton("URL template", &mode_, 0);
    ImGui::SameLine();
    ImGui::RadioButton("CSV host list", &mode_, 1);

    if (mode_ == 0) {
      ImGui::SetNextItemWidth(-140);
      ImGui::InputText("URL template", &s.url_template);
      ui::HelpMarker("Placeholders: {ip} {port} {device} {profile} {index} {user} {password}\n"
                     "e.g. rtsp://{ip}:{port}/{device}/{profile}\n"
                     "     rtsp://{user}:{password}@{ip}:554/0/recording/backup.smp");
      ImGui::SetNextItemWidth(140);
      ImGui::InputText("Server IP", &s.server_ip);
      ImGui::SameLine();
      ImGui::SetNextItemWidth(90);
      ImGui::InputInt("Port", &s.server_port, 0);
      ImGui::SameLine();
      ImGui::Checkbox("{device} = index", &s.device_id_by_index);
      if (!s.device_id_by_index) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(300);
        ImGui::InputTextWithHint("Device UUID", "uuid", &s.device_uuid);
      }
      ImGui::SetNextItemWidth(90);
      ImGui::InputInt("Sessions", &s.session_count, 0);
      s.session_count = std::clamp(s.session_count, 1, 4096);
      ImGui::SameLine();
      ImGui::SetNextItemWidth(90);
      ImGui::InputInt("Begin index", &s.begin_index, 0);
      ImGui::SameLine();
      int pm = static_cast<int>(s.profile_mode);
      ImGui::SetNextItemWidth(150);
      const char* modes[] = {"primary", "secondary", "primary + secondary"};
      if (ImGui::Combo("Profiles", &pm, modes, 3))
        s.profile_mode = static_cast<tester::RtspProfileMode>(pm);
    } else {
      if (ImGui::Button("Browse...")) {
        std::string p = ui::OpenFileDialog(kCsvFilter, "");
        if (!p.empty())
          s.csv_path = p;
      }
      ImGui::SameLine();
      ImGui::SetNextItemWidth(-140);
      ImGui::InputTextWithHint("CSV file", "lines of: ip,port", &s.csv_path);
      ImGui::SetNextItemWidth(-140);
      ImGui::InputText("URL template##csv", &s.csv_url_template);
      ui::HelpMarker("Placeholders: {ip} {port} {user} {password} {index}");
    }

    ImGui::SetNextItemWidth(80);
    ImGui::InputInt("Timeout (s)", &s.timeout_sec, 0);
    s.timeout_sec = std::clamp(s.timeout_sec, 1, 120);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    ImGui::InputText("User", &s.user);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220);
    ImGui::InputText("Password env var", &s.password_env);
    ImGui::SameLine();
    const bool has_pw = !tester::ReadPasswordFromEnv(s.password_env).empty();
    if (has_pw)
      ImGui::TextColored(ui::ColorOk(), "(set)");
    else
      ImGui::TextColored(ui::ColorDim(), "(not set - URLs without credentials)");
    ui::HelpMarker("The password is never stored in settings.ini or shown on screen.\n"
                   "Set it before starting the tester, e.g.  setx RTSP_TESTER_PASSWORD <password>");
  }

  if (!running) {
    ui::DisabledScope d(stopping);
    if (ImGui::Button("Start", ImVec2(120, 0)))
      Start(ctx);
  } else {
    if (ImGui::Button("Stop", ImVec2(120, 0))) {
      auto test = test_;
      stop_task_.Start([test]() {
        try {
          test->Stop();
          return true;
        } catch (...) {  // never let a worker exception reach the UI thread
          return false;
        }
      });
    }
  }
  ImGui::SameLine();
  if (stopping)
    ImGui::TextColored(ui::ColorWarn(), "closing sessions...");
  else if (!message_.empty())
    ui::StatusText(message_ok_, message_);

  if (!stopping)
    stats_ = test_->Snapshot();
  DrawStats();
  ImGui::End();
}

void RtspPanel::DrawStats() {
  size_t playing = 0, failed = 0, connecting = 0;
  double fps = 0;
  uint64_t drops = 0, frames = 0;
  for (const auto& st : stats_) {
    playing += st.state == tester::SessionState::Playing;
    failed += st.state == tester::SessionState::Failed;
    connecting += st.state == tester::SessionState::Connecting;
    fps += st.fps;
    drops += st.drops;
    frames += st.frames;
  }
  ImGui::Separator();
  ImGui::Text("Sessions %zu | playing %zu | connecting %zu | failed %zu | total fps %.1f | frames %llu | drops %llu", stats_.size(), playing,
              connecting, failed, fps, static_cast<unsigned long long>(frames), static_cast<unsigned long long>(drops));

  const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                                ImGuiTableFlags_BordersV | ImGuiTableFlags_Resizable | ImGuiTableFlags_Hideable |
                                ImGuiTableFlags_SizingFixedFit;
  if (ImGui::BeginTable("rtsp_stats", 15, flags)) {
    ImGui::TableSetupScrollFreeze(2, 1);
    ImGui::TableSetupColumn("#");
    ImGui::TableSetupColumn("Session");
    ImGui::TableSetupColumn("State");
    ImGui::TableSetupColumn("FPS");
    ImGui::TableSetupColumn("Avg FPS");
    ImGui::TableSetupColumn("Frames");
    ImGui::TableSetupColumn("Drops");
    ImGui::TableSetupColumn("Reorders");
    ImGui::TableSetupColumn("Last frame#");
    ImGui::TableSetupColumn("Idle ms");
    ImGui::TableSetupColumn("Connect ms");
    ImGui::TableSetupColumn("1st frame ms");
    ImGui::TableSetupColumn("Size");
    ImGui::TableSetupColumn("MB");
    ImGui::TableSetupColumn("URL / error");
    ImGui::TableHeadersRow();
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(stats_.size()));
    while (clipper.Step()) {
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
        const auto& st = stats_[static_cast<size_t>(i)];
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::Text("%d", st.id);
        ImGui::TableSetColumnIndex(1);
        ImGui::TextUnformatted(st.label.c_str());
        ImGui::TableSetColumnIndex(2);
        ImVec4 c = st.state == tester::SessionState::Playing  ? ui::ColorOk()
                   : st.state == tester::SessionState::Failed ? ui::ColorError()
                                                              : ui::ColorWarn();
        if (st.state == tester::SessionState::Playing && st.idle_ms > 3000)
          c = ui::ColorWarn();
        ImGui::TextColored(c, "%s", tester::SessionStateName(st.state));
        ImGui::TableSetColumnIndex(3);
        ImGui::Text("%.1f", st.fps);
        ImGui::TableSetColumnIndex(4);
        ImGui::Text("%.2f", st.avg_fps);
        ImGui::TableSetColumnIndex(5);
        ImGui::Text("%llu", static_cast<unsigned long long>(st.frames));
        ImGui::TableSetColumnIndex(6);
        if (st.drops)
          ImGui::TextColored(ui::ColorWarn(), "%llu", static_cast<unsigned long long>(st.drops));
        else
          ImGui::TextUnformatted("0");
        ImGui::TableSetColumnIndex(7);
        ImGui::Text("%llu", static_cast<unsigned long long>(st.reorders));
        ImGui::TableSetColumnIndex(8);
        ImGui::Text("%lld", static_cast<long long>(st.last_frame_number));
        ImGui::TableSetColumnIndex(9);
        ImGui::Text("%.0f", st.idle_ms);
        ImGui::TableSetColumnIndex(10);
        ImGui::Text("%.0f", st.connect_ms);
        ImGui::TableSetColumnIndex(11);
        ImGui::Text("%.0f", st.first_frame_ms);
        ImGui::TableSetColumnIndex(12);
        if (st.width)
          ImGui::Text("%dx%d", st.width, st.height);
        ImGui::TableSetColumnIndex(13);
        ImGui::Text("%.1f", st.bytes / (1024.0 * 1024.0));
        ImGui::TableSetColumnIndex(14);
        if (!st.error.empty())
          ImGui::TextColored(ui::ColorError(), "%s | %s", st.error.c_str(), st.display_url.c_str());
        else
          ImGui::TextUnformatted(st.display_url.c_str());
      }
    }
    ImGui::EndTable();
  }
}
