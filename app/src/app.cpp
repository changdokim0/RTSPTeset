#include "app.h"

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <string>

#include "tester/time_util.h"

#include "imgui.h"
#include "imgui_internal.h"  // DockBuilder API for the default layout
#include "panels/archive_file_panel.h"
#include "panels/archive_reader_panel.h"
#include "panels/log_panel.h"
#include "panels/rtsp_panel.h"
#include "tester/archive_reader_session.h"

App::App(ID3D11Device* device, ID3D11DeviceContext* context) {
  ctx_.device = device;
  ctx_.context = context;
  ctx_.settings_path = tester::Settings::DefaultPath();
  ctx_.settings.Load(ctx_.settings_path);
  ctx_.log = tester::InstallLogBuffer();
  ctx_.preview.SetLive(&ctx_.live);

  // ---- Register test panels here ----
  auto file_panel = std::make_unique<ArchiveFilePanel>();
  file_panel_ = file_panel.get();
  panels_.push_back(std::move(file_panel));
  auto reader_panel = std::make_unique<ArchiveReaderPanel>();
  ctx_.preview.SetPlayback(&ctx_.playback, reader_panel->Name());  // the timeline plays the reader's channel
  panels_.push_back(std::move(reader_panel));
  panels_.push_back(std::make_unique<RtspPanel>());
  panels_.push_back(std::make_unique<LogPanel>());
}

App::~App() {
  ctx_.SaveSettings();
  panels_.clear();                  // stops running RTSP sessions / waits for worker jobs
  ctx_.playback.Shutdown();         // player thread uses ArchiveManager: stop it first
  tester::ShutdownArchiveManager();  // joins ArchiveManager's worker threads (if it was used)
}

void App::ResetPreviewWhenOwnerLeaves() {
  // On screen: the window was submitted this frame and is neither a docked tab behind another
  // one nor collapsed (both skip their items).
  auto on_screen = [](const char* name) {
    const ImGuiWindow* w = ImGui::FindWindowByName(name);
    return w && w->Active && !w->SkipItems;
  };
  std::vector<std::string> shown;
  for (const auto& p : panels_)
    if (p->visible && on_screen(p->Name()))
      shown.push_back(p->Name());

  auto contains = [](const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); };
  const std::string owner = ctx_.preview.Owner();
  if (!owner.empty() && contains(shown_panels_, owner) && !contains(shown, owner)) {
    // The Frame Preview docked as a tab next to its owner hides the owner while it is looked at:
    // that is not leaving.
    const ImGuiWindow* ow = ImGui::FindWindowByName(owner.c_str());
    const ImGuiWindow* pw = ImGui::FindWindowByName("Frame Preview");
    const bool preview_in_its_place = ow && pw && ow->DockNode && ow->DockNode == pw->DockNode;
    if (!preview_in_its_place)
      ctx_.preview.Reset();
  }
  shown_panels_ = std::move(shown);
}

void App::BuildDefaultLayout(unsigned int dockspace_id) {
  ImGui::DockBuilderRemoveNode(dockspace_id);
  ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
  ImGui::DockBuilderSetNodeSize(dockspace_id, ImGui::GetMainViewport()->WorkSize);
  ImGuiID main = dockspace_id;
  ImGuiID bottom = ImGui::DockBuilderSplitNode(main, ImGuiDir_Down, 0.22f, nullptr, &main);
  ImGuiID right = ImGui::DockBuilderSplitNode(main, ImGuiDir_Right, 0.36f, nullptr, &main);
  ImGuiID right_bottom = ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 0.45f, nullptr, &right);
  ImGui::DockBuilderDockWindow("Archive File", main);
  ImGui::DockBuilderDockWindow("Archive Reader", main);
  ImGui::DockBuilderDockWindow("RTSP Load Test", main);
  ImGui::DockBuilderDockWindow("Frame Preview", right);
  ImGui::DockBuilderDockWindow("File Analysis", right_bottom);
  ImGui::DockBuilderDockWindow("Log", bottom);
  ImGui::DockBuilderFinish(dockspace_id);
}

void App::DrawMenu(bool& quit) {
  if (!ImGui::BeginMainMenuBar())
    return;
  if (ImGui::BeginMenu("File")) {
    if (ImGui::MenuItem("Open archive file...", "Ctrl+O")) {
      file_panel_->visible = true;
      file_panel_->RequestOpenDialog();
    }
    if (ImGui::MenuItem("Save settings"))
      ctx_.SaveSettings();
    ImGui::Separator();
    if (ImGui::MenuItem("Exit"))
      quit = true;
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("View")) {
    for (auto& p : panels_)
      ImGui::MenuItem(p->Name(), nullptr, &p->visible);
    ImGui::MenuItem("Frame Preview", nullptr, &show_preview_);
    ImGui::Separator();
    if (ImGui::MenuItem("Reset layout"))
      reset_layout_ = true;
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Help")) {
    if (ImGui::MenuItem("About"))
      show_about_ = true;
    ImGui::EndMenu();
  }
  ImGui::SameLine(ImGui::GetWindowWidth() - 220);
  ImGui::TextDisabled("%.0f fps | settings.ini", ImGui::GetIO().Framerate);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s", ctx_.settings_path.u8string().c_str());
  ImGui::EndMainMenuBar();
}

namespace {
bool SelfTestEnabled() {
  // BLAZE_TESTER_SELFTEST=peek: drive the timeline through the real UI path, write selftest.log, quit.
  static const bool on = [] {
    char buf[16] = {};
    return GetEnvironmentVariableA("BLAZE_TESTER_SELFTEST", buf, sizeof(buf)) > 0 && std::string(buf) == "peek";
  }();
  return on;
}
double MsBetween(std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) {
  return std::chrono::duration<double, std::milli>(b - a).count();
}
}  // namespace

void App::BeforeNewFrame() {
  if (SelfTestEnabled())
    ctx_.playback.SelfTestInject();
}

void App::Frame(bool& quit) {
  using SteadyClock = std::chrono::steady_clock;
  const bool selftest = SelfTestEnabled();
  static SteadyClock::time_point prev_frame{};
  const auto frame_start = SteadyClock::now();
  const double interval = prev_frame == SteadyClock::time_point{} ? 0.0 : MsBetween(prev_frame, frame_start);
  prev_frame = frame_start;
  std::string breakdown;
  auto timed = [&](const char* name, auto&& fn) {
    const auto t0 = SteadyClock::now();
    fn();
    if (selftest) {
      char b[96];
      snprintf(b, sizeof(b), " %s %.1f", name, MsBetween(t0, SteadyClock::now()));
      breakdown += b;
    }
  };
  if (selftest) {
    const std::string log_path = tester::WideToUtf8((ctx_.settings_path.parent_path() / L"selftest.log").wstring());
    if (ctx_.playback.SelfTestStep(log_path)) {
      // Shared position: the Archive Reader 'Time' field must follow the timeline.
      FILE* f = nullptr;
      if (fopen_s(&f, log_path.c_str(), "a") == 0 && f) {
        const std::string expect = std::to_string(ctx_.playback.CursorMs());
        fprintf(f, "sync: timeline %s, Archive Reader Time '%s' -> %s\n", expect.c_str(), ctx_.settings.archive.seek_time.c_str(),
                ctx_.settings.archive.seek_time == expect ? "OK" : "MISMATCH");
        fclose(f);
      }
      quit = true;
    }
  }
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_O)) {
    file_panel_->visible = true;
    file_panel_->RequestOpenDialog();
  }
  DrawMenu(quit);

  const ImGuiID dockspace_id = ImGui::GetID("MainDockSpace");
  if (reset_layout_ || ImGui::DockBuilderGetNode(dockspace_id) == nullptr) {
    BuildDefaultLayout(dockspace_id);
    reset_layout_ = false;
  }
  ImGui::DockSpaceOverViewport(dockspace_id, ImGui::GetMainViewport());

  for (auto& p : panels_) {
    if (p->visible)
      timed(p->Name(), [&] { p->Draw(ctx_); });
  }
  ResetPreviewWhenOwnerLeaves();  // before the preview is drawn, so it is empty this frame
  if (show_preview_)
    timed("Frame Preview", [&] { ctx_.preview.DrawWindow(ctx_.device, ctx_.context, ctx_.settings.archive.hw_decode, &show_preview_); });
  if (selftest)
    ctx_.playback.SelfTestFrame(interval, MsBetween(frame_start, SteadyClock::now()), breakdown);

  if (show_about_) {
    ImGui::OpenPopup("About");
    show_about_ = false;
  }
  if (ImGui::BeginPopupModal("About", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text("BLAZE Archive Tester");
    ImGui::Separator();
    ImGui::Text("Test harness for archive_manager (read path) and RTSP streaming.");
    ImGui::Text("UI: Dear ImGui %s", IMGUI_VERSION);
    if (ImGui::Button("Close", ImVec2(120, 0)))
      ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
}
