#include "panels/blaze_test_view.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <set>

#include "imgui.h"
#include "tester/rtsp_session_builder.h"
#include "tester/time_util.h"
#include "widgets/ui_util.h"

namespace {

constexpr uint64_t kHourMs = 3600ull * 1000;
constexpr const char* kRangeLabels[] = {"1 hour", "6 hours", "24 hours", "7 days", "30 days"};
constexpr uint64_t kRangeMs[] = {kHourMs, 6 * kHourMs, 24 * kHourMs, 7 * 24 * kHourMs, 30 * 24 * kHourMs};
constexpr size_t kMaxTimelineRows = 16;
constexpr size_t kVisibleChannelRows = 10;

std::string Lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

bool Matches(const tester::BlazeChannel& c, const std::string& filter) {
  if (filter.empty())
    return true;
  const std::string f = Lower(filter);
  for (const std::string& field : {c.name, c.id, c.status, c.recording_mode, std::to_string(c.index)})
    if (Lower(field).find(f) != std::string::npos)
      return true;
  return false;
}

std::string FormatSpan(uint64_t ms) {
  const uint64_t minutes = ms / 60000;
  char buf[32];
  if (minutes >= 24 * 60)
    snprintf(buf, sizeof(buf), "%llud %lluh", minutes / (24 * 60), minutes / 60 % 24);
  else
    snprintf(buf, sizeof(buf), "%lluh %02llum", minutes / 60, minutes % 60);
  return buf;
}

}  // namespace

void BlazeTestView::Poll() {
  if (auto r = connect_task_.TakeIfReady()) {
    if (!r->error.empty()) {
      client_.reset();
      status_ = r->error;
      status_ok_ = false;
    } else {
      client_ = r->client;
      channels_ = std::move(r->channels);
      select_from_server_ = true;
      timelines_.clear();
      common_.clear();
      timeline_status_.clear();
      const auto& sys = client_->System();
      status_ = "logged in" + (sys.system_name.empty() ? std::string() : " to " + sys.system_name) +
                (sys.version.empty() ? std::string() : " (v" + sys.version + ")") + (client_->Https() ? ", HTTPS" : ", HTTP (not encrypted)") +
                " - " + std::to_string(channels_.size()) + " channel(s)";
      status_ok_ = true;
    }
  }
  if (auto t = timeline_task_.TakeIfReady()) {
    timelines_ = std::move(*t);
    common_ = tester::CommonRanges(timelines_);
    recorded_from_ms_ = 0;
    recorded_to_ms_ = 0;
    for (const auto& c : timelines_) {
      if (c.oldest_ms && (!recorded_from_ms_ || c.oldest_ms < recorded_from_ms_))
        recorded_from_ms_ = c.oldest_ms;
      recorded_to_ms_ = std::max(recorded_to_ms_, c.latest_ms);
    }
    const size_t failed = std::count_if(timelines_.begin(), timelines_.end(), [](const tester::ChannelTimeline& c) { return !c.error.empty(); });
    uint64_t common_ms = 0;
    for (const auto& r : common_)
      common_ms += r.end_ms - r.begin_ms;
    timeline_status_ = std::to_string(timelines_.size() - failed) + " channel(s) loaded" +
                       (failed ? ", " + std::to_string(failed) + " failed" : std::string()) + " - recorded by all: " + FormatSpan(common_ms);
    timeline_ok_ = failed == 0;
  }
}

void BlazeTestView::Login(const tester::RtspSettings& s) {
  const auto server = tester::ParseBlazeServer(s.blaze_server);
  if (!server) {
    status_ = "enter the server as host:port";
    status_ok_ = false;
    return;
  }
  if (s.user.empty()) {
    status_ = "enter the user";
    status_ok_ = false;
    return;
  }
  const std::string password = tester::ReadPasswordFromEnv(s.password_env);
  if (password.empty()) {
    status_ = "the password is not set (user env var " + s.password_env + ")";
    status_ok_ = false;
    return;
  }
  auto client = std::make_shared<tester::BlazeClient>(*server, s.user, password, s.blaze_ignore_cert);
  status_ = "logging in to " + server->HostPort() + "...";
  status_ok_ = true;
  connect_task_.Start([client]() {
    ConnectResult r;
    r.client = client;
    if (!client->Connect()) {
      r.error = client->Error();
      return r;
    }
    if (auto channels = client->Channels())
      r.channels = std::move(*channels);
    else
      r.error = client->Error();
    return r;
  });
}

void BlazeTestView::DrawServer(tester::RtspSettings& s) {
  ImGui::SetNextItemWidth(200);
  ImGui::InputTextWithHint("Server", "host:port", &s.blaze_server);
  ImGui::SameLine();
  ImGui::Checkbox("Ignore certificate errors", &s.blaze_ignore_cert);
  ui::HelpMarker("Blaze servers usually have a self-signed certificate.\n"
                 "RTSP URLs: rtsp://server/<uuid>/<profile>, playback rtsp://server/playback/<uuid>/<profile>.");
}

bool BlazeTestView::DrawLogin() {
  Poll();
  bool clicked = false;
  {
    ui::DisabledScope d(connect_task_.Busy() || timeline_task_.Busy());
    clicked = ImGui::Button(connect_task_.Busy() ? "Logging in...###blaze_login" : "Login###blaze_login");
  }
  ui::HelpMarker("Logs in to the Blaze REST API (HTTPS on the RTSP port) and lists the cameras.\n"
                 "The checked cameras become the RTSP sessions; all are checked the first time.");
  if (!status_.empty()) {
    ImGui::SameLine();
    ui::StatusText(status_ok_, status_);
  }
  return clicked;
}

void BlazeTestView::DrawChannels(tester::RtspSettings& s) {
  ImGui::TextUnformatted("Profiles");
  ImGui::SameLine();
  ImGui::Checkbox("primary", &s.blaze_primary);
  ImGui::SameLine();
  ImGui::Checkbox("secondary", &s.blaze_secondary);

  const std::vector<std::string> list = tester::ParseUuids(s.uuids);
  std::set<std::string> selected(list.begin(), list.end());
  if (channels_.empty()) {
    ImGui::TextDisabled("%zu camera(s) selected - log in to choose cameras from the server", selected.size());
    return;
  }

  bool changed = false;
  if (select_from_server_) {
    select_from_server_ = false;
    std::set<std::string> on_server;
    for (const auto& c : channels_)
      if (selected.count(c.id))
        on_server.insert(c.id);
    if (on_server.empty())
      for (const auto& c : channels_)
        on_server.insert(c.id);
    selected = std::move(on_server);
    changed = true;
  }
  std::vector<size_t> shown;
  for (size_t i = 0; i < channels_.size(); ++i)
    if (Matches(channels_[i], filter_))
      shown.push_back(i);
  ImGui::SetNextItemWidth(200);
  ImGui::InputTextWithHint("##channel_filter", "filter", &filter_);
  ImGui::SameLine();
  const bool all = ImGui::SmallButton("All");
  ImGui::SameLine();
  const bool none = ImGui::SmallButton("None");
  if (all || none) {
    for (size_t i : shown)
      if (all)
        selected.insert(channels_[i].id);
      else
        selected.erase(channels_[i].id);
    changed = true;
  }
  ImGui::SameLine();
  ImGui::TextDisabled("%zu / %zu selected", selected.size(), channels_.size());

  const float rows = static_cast<float>(std::min(shown.size(), kVisibleChannelRows)) + 1.5f;
  const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable;
  if (ImGui::BeginTable("##blaze_channels", 6, flags, ImVec2(-1, rows * ImGui::GetFrameHeightWithSpacing()))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("##on", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
    ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 36);
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 100);
    ImGui::TableSetupColumn("Recording", ImGuiTableColumnFlags_WidthFixed, 130);
    ImGui::TableSetupColumn("UUID", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableHeadersRow();
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(shown.size()));
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const auto& c = channels_[shown[row]];
        ImGui::PushID(c.id.c_str());
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        bool on = selected.count(c.id) > 0;
        if (ImGui::Checkbox("##on", &on)) {
          if (on)
            selected.insert(c.id);
          else
            selected.erase(c.id);
          changed = true;
        }
        ImGui::TableNextColumn();
        ImGui::Text("%d", c.index);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(c.name.c_str());
        ImGui::TableNextColumn();
        ImGui::TextColored(c.status == "Ok" ? ui::ColorOk() : ui::ColorWarn(), "%s", c.status.c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(c.recording_mode.c_str());
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", c.id.c_str());
        ImGui::PopID();
      }
    }
    ImGui::EndTable();
  }
  if (changed) {
    std::string text;
    for (const auto& c : channels_)
      if (selected.count(c.id))
        text += c.id + "\n";
    s.uuids = text;
  }
}

void BlazeTestView::LoadTimeline(const tester::RtspSettings& s, std::vector<std::string> ids, uint64_t from, uint64_t to) {
  const std::string type = s.blaze_primary ? "primary" : "secondary";
  window_ = {from, to};
  timeline_status_ = "loading " + std::to_string(ids.size()) + " channel(s)...";
  timeline_ok_ = true;
  timeline_task_.Start([client = client_, ids = std::move(ids), type, from, to]() {
    std::vector<tester::ChannelTimeline> out;
    for (const auto& id : ids)
      out.push_back(client->Timeline(id, type, from, to));
    return out;
  });
}

std::string BlazeTestView::ChannelLabel(const std::string& id) const {
  for (const auto& c : channels_)
    if (c.id == id)
      return std::to_string(c.index) + " " + c.name;
  return id.substr(0, 8);
}

std::optional<uint64_t> BlazeTestView::DrawTimeline(const tester::RtspSettings& s) {
  Poll();
  std::vector<std::string> ids = tester::ParseUuids(s.uuids);
  {
    ui::DisabledScope d(!client_ || ids.empty() || connect_task_.Busy() || timeline_task_.Busy());
    if (ImGui::Button(timeline_task_.Busy() ? "Loading...###blaze_timeline" : "Load timeline###blaze_timeline")) {
      const uint64_t now = tester::NowEpochMs();
      LoadTimeline(s, ids, now - kRangeMs[std::clamp(range_index_, 0, static_cast<int>(std::size(kRangeMs)) - 1)], now);
    }
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(100);
  ImGui::Combo("##timeline_range", &range_index_, kRangeLabels, static_cast<int>(std::size(kRangeLabels)));
  ImGui::SameLine();
  if (!client_)
    ImGui::TextDisabled("log in to load the recording timeline");
  else if (ids.empty())
    ImGui::TextDisabled("select channels");
  else if (!timeline_status_.empty())
    ui::StatusText(timeline_ok_, timeline_status_);
  if (timelines_.empty())
    return std::nullopt;
  if (recorded_to_ms_ > recorded_from_ms_) {
    ImGui::TextDisabled("recorded %s ~ %s", tester::FormatLocal(recorded_from_ms_).substr(0, 16).c_str(),
                        tester::FormatLocal(recorded_to_ms_).substr(0, 16).c_str());
    ImGui::SameLine();
    ui::DisabledScope d(!client_ || ids.empty() || connect_task_.Busy() || timeline_task_.Busy());
    if (ImGui::SmallButton("Load all"))
      LoadTimeline(s, ids, recorded_from_ms_, recorded_to_ms_ + 1);
  }

  std::vector<ui::TimelineRow> rows;
  rows.push_back({"recorded by all", common_, IM_COL32(90, 200, 120, 255), {}});
  for (size_t i = 0; i < timelines_.size() && i < kMaxTimelineRows; ++i)
    rows.push_back({ChannelLabel(timelines_[i].channel_id), timelines_[i].ranges, 0, timelines_[i].error});

  std::optional<uint64_t> picked;
  const std::optional<uint64_t> start = tester::ParseTime(s.playback_start);
  if (start && !common_.empty() && !tester::ContainsTime(common_, *start)) {
    ImGui::TextColored(ui::ColorWarn(), "The start time is not recorded by every selected channel.");
    ImGui::SameLine();
    if (ImGui::SmallButton("Move to nearest"))
      picked = tester::NearestRecorded(common_, *start);
  }
  if (auto clicked = ui::TimelineBar("blaze_timeline", rows, window_, start))
    picked = clicked;
  if (timelines_.size() > kMaxTimelineRows)
    ImGui::TextDisabled("%zu more channel(s) not shown; 'recorded by all' includes them.", timelines_.size() - kMaxTimelineRows);
  return picked;
}
