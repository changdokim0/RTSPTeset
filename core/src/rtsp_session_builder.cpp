#include "tester/rtsp_session_builder.h"

#include <Windows.h>

#include <algorithm>
#include <map>

#include "tester/time_util.h"

namespace tester {

namespace {

std::string Finish(std::string url, const std::string& password) { return password.empty() ? StripCredentials(url) : url; }

float ParseScale(const std::string& text) {
  try {
    const float v = std::stof(text);
    return v != 0.0f ? v : 1.0f;
  } catch (...) {
    return 1.0f;
  }
}

// Settings shared by every session of a run.
void ApplyCommon(const RtspSettings& s, RtspSessionConfig& c) {
  c.display_url = MaskCredentials(c.url);
  c.timeout_sec = s.timeout_sec;
  c.transport = static_cast<RtspTransport>(std::clamp(s.transport, 0, 2));
  c.playback.enabled = s.playback;
  if (s.playback) {
    c.playback.start_ms = ParseTime(s.playback_start).value_or(0);
    c.playback.end_ms = ParseTime(s.playback_end).value_or(0);
    c.playback.scale = ParseScale(s.playback_scale);
  }
}

}  // namespace

std::string ReadPasswordFromEnv(const std::string& env_name) {
  if (env_name.empty())
    return {};
  char buf[512] = {};
  DWORD n = GetEnvironmentVariableA(env_name.c_str(), buf, sizeof(buf));
  if (n == 0 || n >= sizeof(buf))
    return {};
  return std::string(buf, n);
}

std::string ValidateRtspSettings(const RtspSettings& s) {
  if (!s.playback)
    return {};
  auto start = ParseTime(s.playback_start);
  if (!start)
    return "playback start time is missing or invalid";
  if (!s.playback_end.empty()) {
    auto end = ParseTime(s.playback_end);
    if (!end)
      return "playback end time is invalid";
    if (*end <= *start)
      return "playback end must be after the start";
  }
  return {};
}

RtspLoadOptions LoadOptionsFrom(const RtspSettings& s) {
  RtspLoadOptions o;
  o.connects_per_sec = s.connects_per_sec;
  o.max_concurrent_connects = s.max_concurrent_connects;
  o.reconnect = s.reconnect;
  o.reconnect_delay_ms = s.reconnect_delay_ms;
  return o;
}

std::vector<RtspSessionConfig> BuildTemplateSessions(const RtspSettings& s, const std::string& password) {
  std::vector<std::string> profiles;
  switch (s.profile_mode) {
    case RtspProfileMode::PrimaryOnly: profiles = {"primary"}; break;
    case RtspProfileMode::SecondaryOnly: profiles = {"secondary"}; break;
    default: profiles = {"primary", "secondary"}; break;
  }
  std::vector<RtspSessionConfig> out;
  int id = 0;
  for (int i = s.begin_index; i < s.begin_index + s.session_count; ++i) {
    const std::string device = s.device_id_by_index ? std::to_string(i) : s.device_uuid;
    for (const auto& profile : profiles) {
      std::map<std::string, std::string> vars = {{"ip", s.server_ip},  {"port", std::to_string(s.server_port)},
                                                 {"device", device},   {"profile", profile},
                                                 {"index", std::to_string(i)}, {"user", s.user},
                                                 {"password", password}};
      RtspSessionConfig c;
      c.id = id++;
      c.label = device + " / " + profile;
      c.url = Finish(ExpandTemplate(s.url_template, vars), password);
      ApplyCommon(s, c);
      out.push_back(std::move(c));
    }
  }
  return out;
}

std::vector<RtspSessionConfig> BuildCsvSessions(const RtspSettings& s, const std::vector<std::pair<std::string, std::string>>& hosts,
                                                const std::string& password) {
  std::vector<RtspSessionConfig> out;
  int id = 0;
  for (const auto& [ip, port] : hosts) {
    std::map<std::string, std::string> vars = {{"ip", ip},       {"port", port},         {"user", s.user},
                                               {"password", password}, {"index", std::to_string(id)}};
    RtspSessionConfig c;
    c.id = id++;
    c.label = ip + ":" + port;
    c.url = Finish(ExpandTemplate(s.csv_url_template, vars), password);
    ApplyCommon(s, c);
    out.push_back(std::move(c));
  }
  return out;
}

}  // namespace tester
