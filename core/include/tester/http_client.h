#pragma once

#include <string>
#include <utility>
#include <vector>

namespace tester {

struct HttpRequest {
  std::string method = "GET";
  std::string host;
  int port = 443;
  std::string path = "/";
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
  bool https = true;
  bool ignore_cert_errors = false;
  int timeout_ms = 10000;
};

struct HttpResponse {
  int status = 0;
  std::string body;
  std::string error;
};

HttpResponse SendHttp(const HttpRequest& request);

}  // namespace tester
