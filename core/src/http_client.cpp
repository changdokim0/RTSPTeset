#include "tester/http_client.h"

#include <Windows.h>
#include <winhttp.h>

#include <memory>

#include "tester/time_util.h"

#pragma comment(lib, "winhttp.lib")

namespace tester {

namespace {

struct InternetCloser {
  void operator()(HINTERNET h) const { WinHttpCloseHandle(h); }
};
using InternetHandle = std::unique_ptr<void, InternetCloser>;

HttpResponse Fail(const char* step) {
  const DWORD code = GetLastError();
  wchar_t* buf = nullptr;
  const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_FROM_SYSTEM;
  const DWORD n = FormatMessageW(flags, GetModuleHandleW(L"winhttp.dll"), code, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
  std::string text = n ? WideToUtf8(std::wstring_view(buf, n)) : std::string();
  if (buf)
    LocalFree(buf);
  while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' ' || text.back() == '.'))
    text.pop_back();
  HttpResponse r;
  r.error = std::string(step) + " failed (" + std::to_string(code) + (text.empty() ? "" : ": " + text) + ")";
  return r;
}

}  // namespace

HttpResponse SendHttp(const HttpRequest& request) {
  InternetHandle session(WinHttpOpen(L"BlazeArchiveTester", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
  if (!session)
    return Fail("WinHttpOpen");
  WinHttpSetTimeouts(session.get(), request.timeout_ms, request.timeout_ms, request.timeout_ms, request.timeout_ms);
  InternetHandle connection(WinHttpConnect(session.get(), Utf8ToWide(request.host).c_str(), static_cast<INTERNET_PORT>(request.port), 0));
  if (!connection)
    return Fail("connect");
  InternetHandle req(WinHttpOpenRequest(connection.get(), Utf8ToWide(request.method).c_str(), Utf8ToWide(request.path).c_str(), nullptr,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, request.https ? WINHTTP_FLAG_SECURE : 0));
  if (!req)
    return Fail("open request");
  if (request.https && request.ignore_cert_errors) {
    DWORD security = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID | SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                     SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
    if (!WinHttpSetOption(req.get(), WINHTTP_OPTION_SECURITY_FLAGS, &security, sizeof(security)))
      return Fail("set security flags");
  }
  std::wstring headers;
  for (const auto& [name, value] : request.headers)
    headers += Utf8ToWide(name + ": " + value + "\r\n");
  const DWORD body_size = static_cast<DWORD>(request.body.size());
  if (!WinHttpSendRequest(req.get(), headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), static_cast<DWORD>(headers.size()),
                          body_size ? const_cast<char*>(request.body.data()) : WINHTTP_NO_REQUEST_DATA, body_size, body_size, 0))
    return Fail("send");
  if (!WinHttpReceiveResponse(req.get(), nullptr))
    return Fail("receive");
  DWORD status = 0;
  DWORD status_size = sizeof(status);
  if (!WinHttpQueryHeaders(req.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                           WINHTTP_NO_HEADER_INDEX))
    return Fail("read status");
  HttpResponse out;
  for (;;) {
    DWORD available = 0;
    if (!WinHttpQueryDataAvailable(req.get(), &available))
      return Fail("read body");
    if (available == 0)
      break;
    const size_t old_size = out.body.size();
    out.body.resize(old_size + available);
    DWORD read = 0;
    if (!WinHttpReadData(req.get(), out.body.data() + old_size, available, &read))
      return Fail("read body");
    out.body.resize(old_size + read);
    if (read == 0)
      break;
  }
  out.status = static_cast<int>(status);
  return out;
}

}  // namespace tester
