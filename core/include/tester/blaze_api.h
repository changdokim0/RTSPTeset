#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "tester/http_client.h"
#include "tester/recording_timeline.h"

namespace tester {

struct BlazeServer {
  std::string host;
  int port = 8000;
  std::string HostPort() const { return host + ":" + std::to_string(port); }
};

struct BlazeSystemInfo {
  std::string system_name;
  std::string version;
  std::vector<std::string> api_versions;
};

struct BlazeChannel {
  std::string id;
  std::string name;
  int index = 0;
  std::string status;
  std::string recording_mode;
  std::vector<std::string> profiles;
};

std::optional<BlazeServer> ParseBlazeServer(const std::string& text);
std::string BlazeErrorText(int http_status, const std::string& body);
std::optional<int> BlazeErrorCode(const std::string& body);
std::optional<BlazeSystemInfo> ParseSystemInfo(const std::string& json);
std::optional<std::string> ParseAccessToken(const std::string& json);
std::optional<std::vector<BlazeChannel>> ParseChannels(const std::string& json);
std::optional<ChannelTimeline> ParseTimeline(const std::string& json);

class BlazeClient {
 public:
  BlazeClient(BlazeServer server, std::string user, std::string password, bool ignore_cert_errors);

  bool Connect();
  std::optional<std::vector<BlazeChannel>> Channels();
  ChannelTimeline Timeline(const std::string& channel_id, const std::string& type, uint64_t from_ms, uint64_t to_ms);

  const BlazeServer& Server() const { return server_; }
  const BlazeSystemInfo& System() const { return system_; }
  bool Https() const { return https_; }
  const std::string& Error() const { return error_; }

 private:
  HttpResponse Send(const std::string& method, const std::string& path, const std::string& body, bool authorized) const;
  HttpResponse Get(const std::string& path);
  bool Login();

  BlazeServer server_;
  std::string user_;
  std::string password_;
  bool ignore_cert_errors_ = false;
  bool https_ = true;
  std::string token_;
  BlazeSystemInfo system_;
  std::string error_;
};

}  // namespace tester
