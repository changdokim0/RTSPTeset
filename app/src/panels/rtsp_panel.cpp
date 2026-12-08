#include "panels/rtsp_panel.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "imgui.h"
#include "tester/rtsp_session_builder.h"
#include "tester/time_util.h"
#include "widgets/ui_util.h"

namespace {
const wchar_t kCsvFilter[] = L"CSV (*.csv;*.txt)\0*.csv;*.txt\0All files (*.*)\0*.*\0";
const wchar_t kLogFilter[] = L"Log (*.log;*.txt)\0*.log;*.txt\0All files (*.*)\0*.*\0";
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

void RtspPanel::SavePassword(const tester::RtspSettings& s) {
  if (password_input_.empty())
    return;
  if (tester::SavePasswordToEnv(s.password_env, password_input_)) {
    message_ = "password saved to user env var " + s.password_env;
    message_ok_ = true;
  } else {
    message_ = "could not save the password: the env var name is not valid";  // the name may be a mistyped password
    message_ok_ = false;
  }
  password_input_.clear();
}

void RtspPanel::Start(AppContext& ctx) {
  auto& s = ctx.settings.rtsp;
  SavePassword(s);  // typed but not committed yet (Start clicked straight from the field)
  if (std::string err = tester::ValidateRtspSettings(s); !err.empty()) {
    message_ = err;
    message_ok_ = false;
    return;
  }
  const std::string password = tester::ReadPasswordFromEnv(s.password_env);
  const std::vector<tester::RtspSessionConfig> sessions = tester::BuildSessions(s, password);
  if (sessions.empty()) {
    message_ = "no sessions to start";
    message_ok_ = false;
    return;
  }
  ctx.SaveSettings();
  ctx.preview.StopLive();  // its session is replaced
  test_->Start(sessions, tester::LoadOptionsFrom(s));
  last_refresh_ = {};
  selected_id_ = -1;
  selection_changed_ = false;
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

  if (!stopping && selection_changed_) {
    selection_changed_ = false;
    StartLive(ctx);
  }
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
    int url_mode = static_cast<int>(s.url_mode);
    ImGui::RadioButton("Numbered", &url_mode, 0);
    ImGui::SameLine();
    ImGui::RadioButton("UUID list", &url_mode, 1);
    s.url_mode = static_cast<tester::RtspUrlMode>(url_mode);
    const bool numbered = s.url_mode == tester::RtspUrlMode::Numbered;

    // Each mode keeps its own URL list.
    std::string& urls = s.ActiveUrls();
    ImGui::TextUnformatted("URLs (one per line)");
    ui::HelpMarker(numbered ? "Placeholders: {port} {device} {index} {user} {password}\n"
                              "e.g. rtsp://127.0.0.1:{port}/device/{device}/profile/primary"
                            : "Placeholders: {chUUID} {index} {user} {password}\n"
                              "e.g. rtsp://{user}:{password}@55.101.66.163:8000/{chUUID}/primary\n"
                              "{user}:{password}@ is dropped while the password env var is not set.");
    ImGui::SameLine();
    if (ImGui::SmallButton("Use example"))
      urls = tester::RtspUrlExample(s.url_mode);
    ImGui::InputTextMultiline(numbered ? "##urls" : "##uuid_urls", &urls, ImVec2(-1, ImGui::GetTextLineHeight() * 4));

    if (numbered) {
      ImGui::SetNextItemWidth(90);
      ImGui::InputInt("Channels", &s.channel_count, 0);
      s.channel_count = std::clamp(s.channel_count, 1, 4096);
      ImGui::SameLine();
      ImGui::SetNextItemWidth(90);
      ImGui::InputInt("{port} start", &s.port_start, 0);
      ImGui::SameLine();
      ImGui::Checkbox("+1 per channel##port", &s.port_step);
      ImGui::SameLine();
      ImGui::SetNextItemWidth(90);
      ImGui::InputInt("{device} start", &s.device_start, 0);
      ImGui::SameLine();
      ImGui::Checkbox("+1 per channel##device", &s.device_step);
    } else {
      auto load = [&](const wchar_t* filter, std::vector<std::string> (*parse)(const std::string&)) {
        const std::string p = ui::OpenFileDialog(filter, "");
        if (p.empty())
          return;
        std::ifstream in(std::filesystem::path(tester::Utf8ToWide(p)), std::ios::binary);
        if (!in) {
          message_ = "cannot open: " + p;
          message_ok_ = false;
          return;
        }
        std::ostringstream text;
        text << in.rdbuf();
        const auto uuids = parse(text.str());
        if (uuids.empty()) {
          message_ = "no channel UUIDs in " + p;
          message_ok_ = false;
          return;
        }
        std::string list;
        for (const auto& u : uuids)
          list += u + "\n";
        s.uuids = list;
        message_ = "loaded " + std::to_string(uuids.size()) + " UUID(s) from " + p;
        message_ok_ = true;
      };
      ImGui::TextUnformatted("Channel UUIDs (one per line)");
      ImGui::SameLine();
      if (ImGui::SmallButton("Load CSV..."))
        load(kCsvFilter, tester::ParseUuids);
      ImGui::SameLine();
      if (ImGui::SmallButton("Load Blaze log..."))
        load(kLogFilter, tester::ParseLogChannelUuids);
      ImGui::InputTextMultiline("##uuids", &s.uuids, ImVec2(-1, ImGui::GetTextLineHeight() * 6));
    }

    const size_t lines = tester::ParseUrlLines(urls).size();
    const size_t channels = numbered ? static_cast<size_t>(s.channel_count) : tester::ParseUuids(s.uuids).size();
    ImGui::TextDisabled("%zu channel(s) x %zu URL(s) = %zu session(s)", channels, lines, channels * lines);
    const bool password_set = !tester::ReadPasswordFromEnv(s.password_env).empty();
    for (const auto& c : tester::BuildSessions(s, tester::ReadPasswordFromEnv(s.password_env), 3))
      ImGui::TextDisabled("  %s", c.display_url.c_str());
    ImGui::SetNextItemWidth(120);
    ImGui::InputText("User", &s.user);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160);
    ImGui::InputTextWithHint("Password", password_set ? "saved - type to replace" : "not set", &password_input_,
                             ImGuiInputTextFlags_Password);
    if (ImGui::IsItemDeactivatedAfterEdit())
      SavePassword(s);
    ImGui::SameLine();
    if (password_set) {
      ImGui::TextColored(ui::ColorOk(), "(saved)");
      ImGui::SameLine();
      if (ImGui::SmallButton("Clear##password"))
        tester::SavePasswordToEnv(s.password_env, "");
    } else {
      ImGui::TextColored(ui::ColorDim(), "({user}:{password}@ is removed from URLs)");
    }
    ImGui::SetNextItemWidth(220);
    ImGui::InputText("Stored in user env var", &s.password_env);
    if (!tester::IsEnvVarName(s.password_env)) {
      ImGui::SameLine();
      ImGui::TextColored(ui::ColorError(), "(not a variable name)");
    }
    ui::HelpMarker("The password is saved as this user environment variable (HKCU\\Environment, like setx),\n"
                   "never in settings.ini, and is not shown on screen. setx RTSP_TESTER_PASSWORD <password>\n"
                   "also works. Use a different variable per server to switch between passwords.");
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

void RtspPanel::StartLive(AppContext& ctx) {
  if (selected_id_ < 0 || !test_->Running())
    return;
  std::string label = "#" + std::to_string(selected_id_);
  for (const auto& st : stats_) {
    if (st.id == selected_id_) {
      label += " " + st.label;
      break;
    }
  }
  auto feed = std::make_shared<tester::LiveFeed>();
  if (test_->SetLiveFeed(selected_id_, feed))
    ctx.preview.StartLive(std::move(feed), Name(), label);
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
      const std::string id_label = std::to_string(st.id);
      if (ImGui::Selectable(id_label.c_str(), st.id == selected_id_, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap)) {
        selected_id_ = st.id;
        selection_changed_ = true;
      }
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
