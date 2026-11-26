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
const wchar_t kCsvSaveFilter[] = L"CSV (*.csv)\0*.csv\0All files (*.*)\0*.*\0";
constexpr auto kRefresh = std::chrono::milliseconds(250);

std::string FormatDuration(double s) {
  const int total = static_cast<int>(s);
  char buf[32];
  snprintf(buf, sizeof(buf), "%02d:%02d:%02d", total / 3600, total / 60 % 60, total % 60);
  return buf;
}
}  // namespace

RtspPanel::RtspPanel() : test_(std::make_shared<tester::RtspLoadTest>()) {}

RtspPanel::~RtspPanel() = default;  // stop_task_ waits, then test_ destructor stops sessions

void RtspPanel::Start(AppContext& ctx) {
  auto& s = ctx.settings.rtsp;
  if (std::string err = tester::ValidateRtspSettings(s); !err.empty()) {
    message_ = err;
    message_ok_ = false;
    return;
  }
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
  test_->Start(sessions, tester::LoadOptionsFrom(s));
  last_refresh_ = {};
  message_ = "started " + std::to_string(sessions.size()) + " session(s)";
  message_ok_ = true;
}

void RtspPanel::Draw(AppContext& ctx) {
  if (stop_task_.TakeIfReady()) {
    message_ = "all sessions closed";
    message_ok_ = true;
    last_refresh_ = {};  // show the final results
  }
  if (!ImGui::Begin(Name(), &visible)) {
    ImGui::End();
    return;
  }
  const bool stopping = stop_task_.Busy();
  const bool running = !stopping && test_->Running();  // never touch test_ while Stop() runs on the worker

  DrawSettings(ctx, running || stopping);
  DrawRunBar(ctx, running, stopping);

  if (!stopping && std::chrono::steady_clock::now() - last_refresh_ >= kRefresh) {
    stats_ = test_->Snapshot();
    history_ = test_->History();
    last_refresh_ = std::chrono::steady_clock::now();
  }
  DrawSummary();
  DrawTable();
  ImGui::End();
}

void RtspPanel::DrawSettings(AppContext& ctx, bool locked) {
  auto& s = ctx.settings.rtsp;
  ui::DisabledScope d(locked);

  if (ImGui::CollapsingHeader("Sessions", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::RadioButton("URL template", &mode_, 0);
    ImGui::SameLine();
    ImGui::RadioButton("CSV host list", &mode_, 1);
    if (mode_ == 0) {
      ImGui::SetNextItemWidth(-140);
      ImGui::InputText("URL template", &s.url_template);
      ui::HelpMarker("Placeholders: {ip} {port} {device} {profile} {index} {user} {password}\n"
                     "e.g. rtsp://{ip}:{port}/{device}/{profile}\n"
                     "     rtsp://{user}:{password}@{ip}:554/0/recording/backup.smp  (with Playback below)");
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
    ImGui::SetNextItemWidth(120);
    ImGui::InputText("User", &s.user);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220);
    ImGui::InputText("Password env var", &s.password_env);
    ImGui::SameLine();
    if (!tester::ReadPasswordFromEnv(s.password_env).empty())
      ImGui::TextColored(ui::ColorOk(), "(set)");
    else
      ImGui::TextColored(ui::ColorDim(), "(not set - URLs without credentials)");
    ui::HelpMarker("The password is never stored in settings.ini or shown on screen.\n"
                   "Set it before starting the tester, e.g.  setx RTSP_TESTER_PASSWORD <password>");
  }

  if (ImGui::CollapsingHeader("Stream", ImGuiTreeNodeFlags_DefaultOpen)) {
    const char* transports[] = {"UDP", "TCP (interleaved)", "Multicast"};
    ImGui::SetNextItemWidth(160);
    ImGui::Combo("Transport", &s.transport, transports, 3);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80);
    ImGui::InputInt("Timeout (s)", &s.timeout_sec, 0);
    s.timeout_sec = std::clamp(s.timeout_sec, 1, 120);
    ImGui::SameLine();
    int pb = s.playback ? 1 : 0;
    ImGui::RadioButton("Live", &pb, 0);
    ImGui::SameLine();
    ImGui::RadioButton("Playback", &pb, 1);
    s.playback = pb == 1;
    ui::HelpMarker("Playback sends PLAY with 'Require: onvif-replay' and 'Range: clock=<start>-[<end>]' (UTC).");
    if (s.playback) {
      ui::TimeInput("Start", s.playback_start, 220.0f);
      ImGui::SameLine();
      if (ImGui::SmallButton("-1h"))
        s.playback_start = std::to_string(tester::NowEpochMs() - 3600ull * 1000);
      ui::TimeInput("End", s.playback_end, 220.0f);
      ImGui::SetNextItemWidth(80);
      ImGui::InputText("Scale", &s.playback_scale);
      ui::HelpMarker("Playback speed. The RTSP library always adds 'Scale: 1.000' to the playback range,\n"
                     "so a scale other than 1 may be sent twice; check the server's behaviour.");
    }
  }

  if (ImGui::CollapsingHeader("Load", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::SetNextItemWidth(80);
    ImGui::InputInt("Connects / s", &s.connects_per_sec, 0);
    s.connects_per_sec = std::clamp(s.connects_per_sec, 0, 10000);
    ui::HelpMarker("Ramp-up: new connections per second. 0 = all at once.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80);
    ImGui::InputInt("Max connecting", &s.max_concurrent_connects, 0);
    s.max_concurrent_connects = std::clamp(s.max_concurrent_connects, 1, 1024);
    ui::HelpMarker("Connections in progress at the same time (DESCRIBE / SETUP / PLAY). Stop waits for these.");
    ImGui::SameLine();
    ImGui::Checkbox("Reconnect", &s.reconnect);
    if (s.reconnect) {
      ImGui::SameLine();
      ImGui::SetNextItemWidth(80);
      ImGui::InputInt("Delay (ms)", &s.reconnect_delay_ms, 0);
      s.reconnect_delay_ms = std::clamp(s.reconnect_delay_ms, 0, 600000);
    }
    ui::HelpMarker("Failed or dropped sessions are connected again after the delay.\n"
                   "Recovery time (drop -> playing) and counts are shown per session.");
  }
}

void RtspPanel::DrawRunBar(AppContext& ctx, bool running, bool stopping) {
  ImGui::Separator();
  if (!running) {
    ui::DisabledScope d(stopping);
    if (ImGui::Button("Start", ImVec2(120, 0)))
      Start(ctx);
  } else if (ImGui::Button("Stop", ImVec2(120, 0))) {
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
  ImGui::SameLine();
  {
    ui::DisabledScope d(stopping || stats_.empty());
    if (ImGui::Button("Export CSV"))
      ExportCsv();
  }
  ImGui::SameLine();
  if (running || !stats_.empty())
    ImGui::TextDisabled("%s %s", running ? "running" : "last run", FormatDuration(test_->ElapsedSec()).c_str());
  ImGui::SameLine();
  if (stopping)
    ImGui::TextColored(ui::ColorWarn(), "closing sessions...");
  else if (!message_.empty())
    ui::StatusText(message_ok_, message_);
}

void RtspPanel::ExportCsv() {
  const std::string path = ui::SaveFileDialog(kCsvSaveFilter, L"csv", "");
  if (path.empty())
    return;
  std::ofstream out(std::filesystem::path(tester::Utf8ToWide(path)), std::ios::binary);
  if (!out) {
    message_ = "cannot write " + path;
    message_ok_ = false;
    return;
  }
  tester::WriteStatsCsv(out, stats_);
  message_ = "exported " + std::to_string(stats_.size()) + " session(s) to " + path;
  message_ok_ = true;
}

void RtspPanel::DrawSummary() {
  size_t playing = 0, failed = 0, connecting = 0;
  double fps = 0, mbps = 0;
  uint64_t lost = 0, packets = 0, frames = 0, disconnects = 0;
  for (const auto& st : stats_) {
    playing += st.state == tester::SessionState::Playing;
    failed += st.state == tester::SessionState::Failed;
    connecting += st.state == tester::SessionState::Connecting || st.state == tester::SessionState::Reconnecting;
    fps += st.video.fps;
    mbps += st.video.mbps + st.audio.mbps;
    lost += st.rtp_lost;
    packets += st.rtp_packets;
    frames += st.video.frames;
    disconnects += st.disconnects;
  }
  ImGui::Text("Sessions %zu | playing %zu | connecting %zu | failed %zu | %.1f fps | %.2f Mbps | frames %llu | RTP lost %llu (%.3f%%) | drops %llu",
              stats_.size(), playing, connecting, failed, fps, mbps, static_cast<unsigned long long>(frames),
              static_cast<unsigned long long>(lost), packets + lost ? 100.0 * static_cast<double>(lost) / static_cast<double>(packets + lost) : 0.0,
              static_cast<unsigned long long>(disconnects));

  if (history_.size() < 2)
    return;
  // Last 10 minutes of the aggregate, one sample per second.
  const size_t n = std::min<size_t>(history_.size(), 600);
  const size_t first = history_.size() - n;
  std::vector<float> f(n), m(n), p(n);
  for (size_t i = 0; i < n; ++i) {
    const auto& h = history_[first + i];
    f[i] = static_cast<float>(h.video_fps);
    m[i] = static_cast<float>(h.mbps);
    p[i] = static_cast<float>(h.playing);
  }
  if (ImGui::BeginTable("rtsp_graphs", 3, ImGuiTableFlags_SizingStretchSame)) {
    auto plot = [](const char* id, const std::vector<float>& v, const char* fmt) {
      ImGui::TableNextColumn();
      char overlay[64];
      snprintf(overlay, sizeof(overlay), fmt, v.back());
      ImGui::PlotLines(id, v.data(), static_cast<int>(v.size()), 0, overlay, 0.0f, FLT_MAX, ImVec2(-1, 56));
    };
    plot("##fps", f, "total video fps %.1f");
    plot("##mbps", m, "Mbps %.2f");
    plot("##playing", p, "playing sessions %.0f");
    ImGui::EndTable();
  }
}

void RtspPanel::DrawTable() {
  const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                                ImGuiTableFlags_BordersV | ImGuiTableFlags_Resizable | ImGuiTableFlags_Hideable |
                                ImGuiTableFlags_SizingFixedFit;
  enum Col { kId, kSession, kState, kVideo, kFps, kAvgFps, kMbps, kFrames, kKeyInt, kGop, kLost, kLoss, kReorder, kDup, kTs, kJitter,
             kIdle, kConnect, kFirst, kConns, kRecovery, kAudio, kReplay, kUrl, kCount };
  if (!ImGui::BeginTable("rtsp_stats", kCount, flags))
    return;
  ImGui::TableSetupScrollFreeze(2, 1);
  ImGui::TableSetupColumn("#");
  ImGui::TableSetupColumn("Session");
  ImGui::TableSetupColumn("State");
  ImGui::TableSetupColumn("Video");
  ImGui::TableSetupColumn("FPS");
  ImGui::TableSetupColumn("Avg FPS");
  ImGui::TableSetupColumn("Mbps");
  ImGui::TableSetupColumn("Frames");
  ImGui::TableSetupColumn("Key int ms");
  ImGui::TableSetupColumn("GOP");
  ImGui::TableSetupColumn("RTP lost");
  ImGui::TableSetupColumn("Loss %");
  ImGui::TableSetupColumn("Reorder");
  ImGui::TableSetupColumn("Dup");
  ImGui::TableSetupColumn("TS gap/back");
  ImGui::TableSetupColumn("Jitter ms");
  ImGui::TableSetupColumn("Idle ms");
  ImGui::TableSetupColumn("Connect ms");
  ImGui::TableSetupColumn("1st frame ms");
  ImGui::TableSetupColumn("Conn/Drop");
  ImGui::TableSetupColumn("Recovery ms");
  ImGui::TableSetupColumn("Audio", ImGuiTableColumnFlags_DefaultHide);
  ImGui::TableSetupColumn("Replay #", ImGuiTableColumnFlags_DefaultHide);
  ImGui::TableSetupColumn("URL / error");
  ImGui::TableHeadersRow();

  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(stats_.size()));
  while (clipper.Step()) {
    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
      const auto& st = stats_[static_cast<size_t>(i)];
      ImGui::TableNextRow();
      auto col = [](int c) { ImGui::TableSetColumnIndex(c); };
      auto warn_u64 = [](uint64_t v) {
        if (v)
          ImGui::TextColored(ui::ColorWarn(), "%llu", static_cast<unsigned long long>(v));
        else
          ImGui::TextDisabled("0");
      };
      col(kId);
      ImGui::Text("%d", st.id);
      col(kSession);
      ImGui::TextUnformatted(st.label.c_str());
      col(kState);
      ImVec4 c = st.state == tester::SessionState::Playing  ? ui::ColorOk()
                 : st.state == tester::SessionState::Failed ? ui::ColorError()
                 : st.state == tester::SessionState::Closed ? ui::ColorDim()
                                                            : ui::ColorWarn();
      if (st.state == tester::SessionState::Playing && st.idle_ms > 3000)
        c = ui::ColorWarn();  // connected but no video
      ImGui::TextColored(c, "%s", tester::SessionStateName(st.state));
      col(kVideo);
      if (!st.video_codec.empty())
        ImGui::Text("%s %dx%d", st.video_codec.c_str(), st.width, st.height);
      col(kFps);
      ImGui::Text("%.1f", st.video.fps);
      col(kAvgFps);
      ImGui::Text("%.2f", st.avg_fps);
      col(kMbps);
      ImGui::Text("%.2f", st.video.mbps);
      col(kFrames);
      ImGui::Text("%llu", static_cast<unsigned long long>(st.video.frames));
      col(kKeyInt);
      ImGui::Text("%.0f", st.video.key_interval_ms);
      col(kGop);
      ImGui::Text("%llu", static_cast<unsigned long long>(st.video.gop_frames));
      col(kLost);
      warn_u64(st.rtp_lost);
      col(kLoss);
      ImGui::Text("%.3f", st.rtp_loss_rate * 100.0);
      col(kReorder);
      warn_u64(st.rtp_reordered);
      col(kDup);
      warn_u64(st.rtp_duplicates);
      col(kTs);
      if (st.video.ts_gaps || st.video.ts_backwards)
        ImGui::TextColored(ui::ColorWarn(), "%llu / %llu", static_cast<unsigned long long>(st.video.ts_gaps),
                           static_cast<unsigned long long>(st.video.ts_backwards));
      else
        ImGui::TextDisabled("0 / 0");
      col(kJitter);
      ImGui::Text("%.1f", st.video.jitter_ms);
      col(kIdle);
      ImGui::Text("%.0f", st.idle_ms);
      col(kConnect);
      ImGui::Text("%.0f", st.connect_ms);
      col(kFirst);
      ImGui::Text("%.0f", st.first_frame_ms);
      col(kConns);
      ImGui::Text("%llu / %llu", static_cast<unsigned long long>(st.connects), static_cast<unsigned long long>(st.disconnects));
      col(kRecovery);
      if (st.last_recovery_ms > 0)
        ImGui::Text("%.0f", st.last_recovery_ms);
      col(kAudio);
      if (!st.audio_codec.empty())
        ImGui::Text("%s %llu fr", st.audio_codec.c_str(), static_cast<unsigned long long>(st.audio.frames));
      col(kReplay);
      if (st.replay_frame_number)
        ImGui::Text("%lld", static_cast<long long>(st.replay_frame_number));
      col(kUrl);
      if (!st.error.empty())
        ImGui::TextColored(ui::ColorError(), "%s | %s", st.error.c_str(), st.display_url.c_str());
      else
        ImGui::TextUnformatted(st.display_url.c_str());
    }
  }
  ImGui::EndTable();
}
