#include "tester/time_util.h"

#include <Windows.h>

#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>

namespace tester {

namespace {

std::string Format(uint64_t epoch_ms, bool utc) {
  time_t seconds = static_cast<time_t>(epoch_ms / 1000);
  int millis = static_cast<int>(epoch_ms % 1000);
  std::tm tm{};
  if ((utc ? gmtime_s(&tm, &seconds) : localtime_s(&tm, &seconds)) != 0)
    return "-";
  char buf[48];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d.%03d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                tm.tm_min, tm.tm_sec, millis);
  return buf;
}

std::string_view Trim(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
    s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
    s.remove_suffix(1);
  return s;
}

}  // namespace

std::string FormatUtc(uint64_t epoch_ms) { return Format(epoch_ms, true); }
std::string FormatLocal(uint64_t epoch_ms) { return Format(epoch_ms, false); }

std::optional<uint64_t> ParseTime(std::string_view text) {
  text = Trim(text);
  if (text.empty())
    return std::nullopt;

  bool all_digits = true;
  for (char c : text)
    all_digits &= std::isdigit(static_cast<unsigned char>(c)) != 0;
  if (all_digits) {
    if (text.size() > 19)
      return std::nullopt;
    uint64_t v = std::stoull(std::string(text));
    return text.size() <= 10 ? v * 1000 : v;
  }

  bool utc = false;
  if (text.back() == 'Z' || text.back() == 'z') {
    utc = true;
    text.remove_suffix(1);
  }
  int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0, ms = 0;
  char sep = 0;
  std::string str(text);
  int n = std::sscanf(str.c_str(), "%4d-%2d-%2d%c%2d:%2d:%2d", &y, &mo, &d, &sep, &h, &mi, &s);
  if (n != 7 || (sep != ' ' && sep != 'T' && sep != 't'))
    return std::nullopt;
  size_t dot = str.find('.');
  if (dot != std::string::npos) {
    std::string frac = str.substr(dot + 1, 3);
    while (frac.size() < 3)
      frac.push_back('0');
    for (char c : frac)
      if (!std::isdigit(static_cast<unsigned char>(c)))
        return std::nullopt;
    ms = std::stoi(frac);
  }
  if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 60)
    return std::nullopt;

  std::tm tm{};
  tm.tm_year = y - 1900;
  tm.tm_mon = mo - 1;
  tm.tm_mday = d;
  tm.tm_hour = h;
  tm.tm_min = mi;
  tm.tm_sec = s;
  tm.tm_isdst = -1;
  time_t t = utc ? _mkgmtime(&tm) : std::mktime(&tm);
  if (t < 0)
    return std::nullopt;
  return static_cast<uint64_t>(t) * 1000 + static_cast<uint64_t>(ms);
}

uint64_t NowEpochMs() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

std::wstring Utf8ToWide(std::string_view s) {
  if (s.empty())
    return {};
  int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring out(len, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
  return out;
}

std::string WideToUtf8(std::wstring_view s) {
  if (s.empty())
    return {};
  int len = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
  std::string out(len, '\0');
  WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len, nullptr, nullptr);
  return out;
}

std::string Utf8ToAcp(std::string_view s) {
  std::wstring w = Utf8ToWide(s);
  if (w.empty())
    return {};
  int len = WideCharToMultiByte(CP_ACP, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  std::string out(len, '\0');
  WideCharToMultiByte(CP_ACP, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
  return out;
}

}  // namespace tester
