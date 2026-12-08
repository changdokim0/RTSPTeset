#include "tester/rtsp_session_builder.h"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <sstream>
#include <string_view>

#include "tester/time_util.h"

namespace tester {

namespace {

std::string Finish(std::string url, const std::string& password) { return password.empty() ? StripCredentials(url) : url; }

std::string Trim(const std::string& s) {
  const size_t b = s.find_first_not_of(" \t\r\n\xEF\xBB\xBF");
  const size_t e = s.find_last_not_of(" \t\r\n");
  return b == std::string::npos ? std::string() : s.substr(b, e - b + 1);
}

bool IsUuid(std::string_view s) {
  if (s.size() != 36)
    return false;
  for (size_t i = 0; i < s.size(); ++i) {
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (s[i] != '-')
        return false;
    } else if (!std::isxdigit(static_cast<unsigned char>(s[i]))) {
      return false;
    }
  }
  return true;
}

bool FollowsChannelWord(std::string_view before) {
  if (const size_t nl = before.find_last_of("\r\n"); nl != std::string_view::npos)
    before.remove_prefix(nl + 1);
  std::string p(before.substr(before.size() > 32 ? before.size() - 32 : 0));
  std::transform(p.begin(), p.end(), p.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  auto trim_end = [&p](const char* set) {
    const size_t e = p.find_last_not_of(set);
    p.resize(e == std::string::npos ? 0 : e + 1);
  };
  auto ends_with = [&p](std::string_view w) { return p.size() >= w.size() && std::string_view(p).substr(p.size() - w.size()) == w; };
  trim_end(" \t:=[(\"'");
  for (std::string_view tag : {"uuid", "id"})
    if (ends_with(tag)) {
      p.resize(p.size() - tag.size());
      break;
    }
  trim_end(" \t:=[(\"'_");
  for (std::string_view word : {"channel", "ch"})
    if (ends_with(word)) {
      const size_t at = p.size() - word.size();
      return at == 0 || !std::isalnum(static_cast<unsigned char>(p[at - 1]));
    }
  return false;
}

std::string LastSegment(const std::string& url) {
  const std::string path = url.substr(0, url.find('?'));
  return path.substr(path.find_last_of('/') + 1);
}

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
  if (!IsEnvVarName(env_name))
    return {};
  // The user variable (HKCU\Environment) first: the app and `setx` write it there, and processes
  // that are already running only have the value from when they started.
  char buf[512] = {};
  DWORD size = sizeof(buf);
  if (RegGetValueA(HKEY_CURRENT_USER, "Environment", env_name.c_str(), RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS)
    return std::string(buf);
  DWORD n = GetEnvironmentVariableA(env_name.c_str(), buf, sizeof(buf));
  if (n > 0 && n < sizeof(buf))
    return std::string(buf, n);
  return {};
}

bool SavePasswordToEnv(const std::string& env_name, const std::string& password) {
  if (!IsEnvVarName(env_name))
    return false;
  if (password.empty()) {
    // Also drop a value this process inherited, or it would still be found.
    SetEnvironmentVariableA(env_name.c_str(), nullptr);
    const LSTATUS st = RegDeleteKeyValueA(HKEY_CURRENT_USER, "Environment", env_name.c_str());
    return st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND;
  }
  return RegSetKeyValueA(HKEY_CURRENT_USER, "Environment", env_name.c_str(), REG_SZ, password.c_str(),
                         static_cast<DWORD>(password.size() + 1)) == ERROR_SUCCESS;
}

std::string ValidateRtspSettings(const RtspSettings& s) {
  const std::vector<std::string> urls = ParseUrlLines(s.ActiveUrls());
  if (urls.empty())
    return "enter at least one URL";
  if (s.url_mode == RtspUrlMode::UuidList) {
    if (ParseUuids(s.uuids).empty())
      return "no channel UUIDs";
    for (const auto& url : urls)
      if (url.find("{chUUID}") == std::string::npos)
        return "URL has no {chUUID}: " + MaskCredentials(url);
  } else {
    if (s.channel_count < 1)
      return "channel count must be at least 1";
    const int last_port = s.port_start + (s.port_step ? s.channel_count - 1 : 0);
    for (const auto& url : urls)
      if (url.find("{port}") != std::string::npos && (s.port_start < 1 || last_port > 65535))
        return "port must be 1..65535 (last channel: " + std::to_string(last_port) + ")";
  }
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

std::vector<std::string> ParseUrlLines(const std::string& text) {
  std::vector<std::string> out;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    line = Trim(line);
    if (!line.empty() && line[0] != '#')
      out.push_back(line);
  }
  return out;
}

std::vector<std::string> ParseUuids(const std::string& text) {
  std::vector<std::string> out;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    std::replace(line.begin(), line.end(), ';', ',');
    std::replace(line.begin(), line.end(), '\t', ',');
    std::istringstream fields(line);
    std::string field;
    while (std::getline(fields, field, ',')) {
      field = Trim(field);
      if (field.size() >= 2 && field.front() == '"' && field.back() == '"')
        field = field.substr(1, field.size() - 2);
      if (IsUuid(field)) {
        out.push_back(field);
        break;
      }
    }
  }
  return out;
}

std::vector<std::string> ParseLogChannelUuids(const std::string& text) {
  auto is_id_char = [](char c) { return c == '-' || std::isxdigit(static_cast<unsigned char>(c)); };
  std::vector<std::string> out;
  std::set<std::string> seen;
  for (size_t i = 0; i + 36 <= text.size(); ++i) {
    if (text[i + 8] != '-' || (i > 0 && is_id_char(text[i - 1])) || (i + 36 < text.size() && is_id_char(text[i + 36])))
      continue;
    const std::string_view id(text.data() + i, 36);
    if (!IsUuid(id) || !FollowsChannelWord(std::string_view(text.data(), i).substr(i > 64 ? i - 64 : 0)))
      continue;
    std::string key(id);
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (seen.insert(key).second)
      out.emplace_back(id);
    i += 35;
  }
  return out;
}

std::vector<RtspSessionConfig> BuildSessions(const RtspSettings& s, const std::string& password, size_t max_count) {
  const std::vector<std::string> urls = ParseUrlLines(s.ActiveUrls());
  std::vector<std::map<std::string, std::string>> channels;
  if (s.url_mode == RtspUrlMode::UuidList) {
    for (const auto& uuid : ParseUuids(s.uuids))
      channels.push_back({{"chUUID", uuid}, {"label", uuid.substr(0, 8)}});
  } else {
    for (int n = 0; n < s.channel_count && static_cast<size_t>(n) < max_count; ++n) {
      const std::string device = std::to_string(s.device_start + (s.device_step ? n : 0));
      channels.push_back({{"port", std::to_string(s.port_start + (s.port_step ? n : 0))}, {"device", device}, {"label", device}});
    }
  }
  std::vector<RtspSessionConfig> out;
  for (size_t n = 0; n < channels.size(); ++n) {
    auto vars = channels[n];
    vars["index"] = std::to_string(n);
    vars["user"] = s.user;
    vars["password"] = password;
    for (const auto& url : urls) {
      if (out.size() >= max_count)
        return out;
      RtspSessionConfig c;
      c.id = static_cast<int>(out.size());
      c.url = Finish(ExpandTemplate(url, vars), password);
      c.label = vars["label"] + " / " + LastSegment(c.url);
      ApplyCommon(s, c);
      out.push_back(std::move(c));
    }
  }
  return out;
}

}  // namespace tester
