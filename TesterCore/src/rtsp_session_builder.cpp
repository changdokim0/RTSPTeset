#include "tester/rtsp_session_builder.h"

#include <Windows.h>

#include <map>

namespace tester {

namespace {

std::string Finish(std::string url, const std::string& password) {
  return password.empty() ? StripCredentials(url) : url;
}

}  // namespace

std::string StripCredentials(const std::string& url) {
  size_t scheme = url.find("://");
  size_t start = scheme == std::string::npos ? 0 : scheme + 3;
  size_t at = url.find('@', start);
  size_t slash = url.find('/', start);
  if (at == std::string::npos || (slash != std::string::npos && slash < at))
    return url;
  return url.substr(0, start) + url.substr(at + 1);
}

std::string ReadPasswordFromEnv(const std::string& env_name) {
  if (env_name.empty())
    return {};
  char buf[512] = {};
  DWORD n = GetEnvironmentVariableA(env_name.c_str(), buf, sizeof(buf));
  if (n == 0 || n >= sizeof(buf))
    return {};
  return std::string(buf, n);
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
      c.display_url = MaskCredentials(c.url);
      c.timeout_sec = s.timeout_sec;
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
    c.display_url = MaskCredentials(c.url);
    c.timeout_sec = s.timeout_sec;
    out.push_back(std::move(c));
  }
  return out;
}

}  // namespace tester
