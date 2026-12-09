#include "tester/blaze_api.h"

#include <algorithm>
#include <cctype>
#include <utility>

#include <nlohmann/json.hpp>

namespace tester {

namespace {

using nlohmann::json;

constexpr int kTokenExpired = 4010001;

json ParseJson(const std::string& text) { return json::parse(text, nullptr, false); }

std::string Text(const json& j, const char* key) {
  const auto it = j.find(key);
  if (it == j.end())
    return {};
  if (it->is_string())
    return it->get<std::string>();
  if (it->is_number_integer())
    return std::to_string(it->get<int64_t>());
  if (it->is_boolean())
    return it->get<bool>() ? "true" : "false";
  return {};
}

uint64_t Uint(const json& j, const char* key) {
  const auto it = j.find(key);
  if (it == j.end())
    return 0;
  if (it->is_number_unsigned())
    return it->get<uint64_t>();
  if (it->is_number_integer())
    return static_cast<uint64_t>(std::max<int64_t>(0, it->get<int64_t>()));
  if (it->is_string()) {
    const std::string s = it->get<std::string>();
    if (!s.empty() && s.size() <= 20 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); }))
      return std::stoull(s);
  }
  return 0;
}

bool Flag(const json& j, const char* key) {
  const auto it = j.find(key);
  return it != j.end() && it->is_boolean() && it->get<bool>();
}

std::string Trim(std::string s) {
  const size_t b = s.find_first_not_of(" \t\r\n");
  const size_t e = s.find_last_not_of(" \t\r\n");
  return b == std::string::npos ? std::string() : s.substr(b, e - b + 1);
}

std::string Describe(const HttpResponse& r) { return r.status ? BlazeErrorText(r.status, r.body) : r.error; }

}  // namespace

std::optional<BlazeServer> ParseBlazeServer(const std::string& text) {
  std::string s = Trim(text);
  if (const size_t scheme = s.find("://"); scheme != std::string::npos)
    s = s.substr(scheme + 3);
  s = s.substr(0, s.find_first_of("/?#"));
  if (const size_t at = s.rfind('@'); at != std::string::npos)
    s = s.substr(at + 1);
  BlazeServer out;
  if (const size_t colon = s.rfind(':'); colon != std::string::npos) {
    const std::string port = s.substr(colon + 1);
    if (port.empty() || port.size() > 5 || !std::all_of(port.begin(), port.end(), [](unsigned char c) { return std::isdigit(c); }))
      return std::nullopt;
    out.port = std::stoi(port);
    if (out.port < 1 || out.port > 65535)
      return std::nullopt;
    s.resize(colon);
  }
  if (s.empty() || s.find_first_of(" \t:[]") != std::string::npos)
    return std::nullopt;
  out.host = s;
  return out;
}

std::optional<int> BlazeErrorCode(const std::string& body) {
  const json j = ParseJson(body);
  if (!j.is_object())
    return std::nullopt;
  const auto it = j.find("code");
  if (it == j.end() || !it->is_number_integer())
    return std::nullopt;
  return static_cast<int>(it->get<int64_t>());
}

std::string BlazeErrorText(int http_status, const std::string& body) {
  std::string text;
  const json j = ParseJson(body);
  if (j.is_object()) {
    const std::string code = Text(j, "code");
    const std::string message = Text(j, "message");
    if (!code.empty())
      text = message.empty() ? "code " + code : message + " (code " + code + ")";
  }
  if (text.empty())
    text = Trim(body.substr(0, 200));
  return "HTTP " + std::to_string(http_status) + (text.empty() ? std::string() : ": " + text);
}

std::optional<BlazeSystemInfo> ParseSystemInfo(const std::string& text) {
  const json j = ParseJson(text);
  if (!j.is_object())
    return std::nullopt;
  BlazeSystemInfo out;
  out.system_name = Text(j, "systemName");
  out.version = Text(j, "version");
  if (const auto it = j.find("supportedApiVersions"); it != j.end() && it->is_array())
    for (const auto& v : *it)
      if (v.is_string())
        out.api_versions.push_back(v.get<std::string>());
  return out;
}

std::optional<std::string> ParseAccessToken(const std::string& text) {
  const json j = ParseJson(text);
  if (!j.is_object())
    return std::nullopt;
  std::string token = Text(j, "accessToken");
  if (token.empty())
    return std::nullopt;
  return token;
}

std::optional<std::vector<BlazeChannel>> ParseChannels(const std::string& text) {
  const json j = ParseJson(text);
  const json* list = nullptr;
  if (j.is_array())
    list = &j;
  else if (j.is_object() && j.contains("channels") && j.at("channels").is_array())
    list = &j.at("channels");
  if (!list)
    return std::nullopt;
  std::vector<BlazeChannel> out;
  for (const auto& c : *list) {
    if (!c.is_object() || Flag(c, "deleted") || Flag(c, "isDeleted"))
      continue;
    BlazeChannel ch;
    ch.id = Text(c, "channelId");
    if (ch.id.empty())
      continue;
    ch.name = Text(c, "channelName");
    ch.index = static_cast<int>(Uint(c, "channelIndex"));
    ch.status = Text(c, "status");
    if (const auto rec = c.find("recording"); rec != c.end() && rec->is_object())
      if (const auto opt = rec->find("recordingOption"); opt != rec->end() && opt->is_object())
        ch.recording_mode = Text(*opt, "mode");
    if (const auto profiles = c.find("profiles"); profiles != c.end() && profiles->is_array())
      for (const auto& p : *profiles)
        if (p.is_object())
          if (std::string type = Text(p, "type"); !type.empty())
            ch.profiles.push_back(std::move(type));
    out.push_back(std::move(ch));
  }
  std::stable_sort(out.begin(), out.end(), [](const BlazeChannel& a, const BlazeChannel& b) { return a.index < b.index; });
  return out;
}

std::optional<ChannelTimeline> ParseTimeline(const std::string& text) {
  const json j = ParseJson(text);
  if (!j.is_object())
    return std::nullopt;
  ChannelTimeline out;
  out.oldest_ms = Uint(j, "oldest");
  out.latest_ms = Uint(j, "latest");
  if (const auto it = j.find("timelines"); it != j.end() && it->is_array())
    for (const auto& t : *it)
      if (t.is_object())
        out.ranges.push_back({Uint(t, "startTime"), Uint(t, "endTime")});
  out.ranges = NormalizeRanges(std::move(out.ranges));
  return out;
}

BlazeClient::BlazeClient(BlazeServer server, std::string user, std::string password, bool ignore_cert_errors)
    : server_(std::move(server)), user_(std::move(user)), password_(std::move(password)), ignore_cert_errors_(ignore_cert_errors) {}

HttpResponse BlazeClient::Send(const std::string& method, const std::string& path, const std::string& body, bool authorized) const {
  HttpRequest r;
  r.method = method;
  r.host = server_.host;
  r.port = server_.port;
  r.path = path;
  r.https = https_;
  r.ignore_cert_errors = ignore_cert_errors_;
  r.headers.emplace_back("Accept", "application/json");
  if (!body.empty())
    r.headers.emplace_back("Content-Type", "application/json");
  if (authorized)
    r.headers.emplace_back("Authorization", "Bearer " + token_);
  r.body = body;
  return SendHttp(r);
}

HttpResponse BlazeClient::Get(const std::string& path) {
  HttpResponse r = Send("GET", path, {}, true);
  if (r.status != 200 && BlazeErrorCode(r.body) == kTokenExpired && Login())
    r = Send("GET", path, {}, true);
  return r;
}

bool BlazeClient::Login() {
  token_.clear();
  const json request = {{"userName", user_}, {"userPassword", password_}, {"passwordEncrypted", "plain"}};
  const HttpResponse r = Send("POST", "/api/v1/auth/tokens", request.dump(-1, ' ', false, json::error_handler_t::replace), false);
  if (r.status / 100 != 2) {
    error_ = "login: " + Describe(r);
    return false;
  }
  auto token = ParseAccessToken(r.body);
  if (!token) {
    error_ = "login: no access token in the response";
    return false;
  }
  token_ = std::move(*token);
  return true;
}

bool BlazeClient::Connect() {
  error_.clear();
  system_ = {};
  https_ = true;
  HttpResponse r = Send("GET", "/api/v1/system", {}, false);
  if (r.status == 0) {
    https_ = false;
    const HttpResponse plain = Send("GET", "/api/v1/system", {}, false);
    if (plain.status == 0) {
      https_ = true;
      error_ = "connect: " + r.error;
      return false;
    }
    r = plain;
  }
  if (r.status == 200)
    if (auto info = ParseSystemInfo(r.body))
      system_ = std::move(*info);
  return Login();
}

std::optional<std::vector<BlazeChannel>> BlazeClient::Channels() {
  const HttpResponse r = Get("/api/v1/channels");
  if (r.status != 200) {
    error_ = "channels: " + Describe(r);
    return std::nullopt;
  }
  auto channels = ParseChannels(r.body);
  if (!channels)
    error_ = "channels: unexpected response";
  return channels;
}

ChannelTimeline BlazeClient::Timeline(const std::string& channel_id, const std::string& type, uint64_t from_ms, uint64_t to_ms) {
  std::string path = "/api/v1/channels/" + channel_id + "/timeline?type=" + type;
  if (from_ms)
    path += "&from=" + std::to_string(from_ms);
  if (to_ms)
    path += "&to=" + std::to_string(to_ms);
  const HttpResponse r = Get(path);
  ChannelTimeline out;
  if (r.status != 200)
    out.error = Describe(r);
  else if (auto parsed = ParseTimeline(r.body))
    out = std::move(*parsed);
  else
    out.error = "unexpected response";
  out.channel_id = channel_id;
  return out;
}

}  // namespace tester
