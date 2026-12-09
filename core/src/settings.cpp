#include "tester/settings.h"

#include <Windows.h>

#include <algorithm>
#include <sstream>

#include "tester/blaze_api.h"
#include "tester/time_util.h"

namespace tester {

namespace {

class IniFile {
 public:
  explicit IniFile(const std::filesystem::path& p) : path_(p.wstring()) {}

  std::string Get(const wchar_t* section, const wchar_t* key, const std::string& def) const {
    std::wstring wdef = Utf8ToWide(def);
    std::wstring buf(4096, L'\0');
    DWORD n = 0;
    while (true) {
      n = GetPrivateProfileStringW(section, key, wdef.c_str(), buf.data(), static_cast<DWORD>(buf.size()), path_.c_str());
      if (n + 1 < buf.size() || buf.size() >= (1u << 24))
        break;
      buf.resize(buf.size() * 4);
    }
    buf.resize(n);
    return WideToUtf8(buf);
  }
  int64_t GetInt(const wchar_t* section, const wchar_t* key, int64_t def) const {
    std::string s = Get(section, key, std::to_string(def));
    try {
      return std::stoll(s);
    } catch (...) {
      return def;
    }
  }
  bool Set(const wchar_t* section, const wchar_t* key, const std::string& value) const {
    return WritePrivateProfileStringW(section, key, Utf8ToWide(value).c_str(), path_.c_str()) != 0;
  }
  bool SetInt(const wchar_t* section, const wchar_t* key, int64_t value) const { return Set(section, key, std::to_string(value)); }
  void Remove(const wchar_t* section, const wchar_t* key) const { WritePrivateProfileStringW(section, key, nullptr, path_.c_str()); }

 private:
  std::wstring path_;
};

std::string EncodeLines(const std::string& text) {
  std::string out;
  for (char c : text) {
    if (c == '\n')
      out.push_back('|');
    else if (c != '\r')
      out.push_back(c);
  }
  return out;
}

std::string DecodeLines(std::string text) {
  std::replace(text.begin(), text.end(), '|', '\n');
  return text;
}

}  // namespace

bool IsEnvVarName(const std::string& name) {
  if (name.empty() || (name[0] >= '0' && name[0] <= '9'))
    return false;
  return std::all_of(name.begin(), name.end(), [](char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
  });
}

std::vector<std::string> SplitList(const std::string& text, char sep) {
  std::vector<std::string> out;
  std::stringstream ss(text);
  std::string item;
  while (std::getline(ss, item, sep)) {
    size_t b = item.find_first_not_of(" \t");
    size_t e = item.find_last_not_of(" \t");
    if (b != std::string::npos)
      out.push_back(item.substr(b, e - b + 1));
  }
  return out;
}

std::string JoinList(const std::vector<std::string>& items, char sep) {
  std::string out;
  for (size_t i = 0; i < items.size(); ++i) {
    if (i)
      out.push_back(sep);
    out += items[i];
  }
  return out;
}

std::filesystem::path Settings::DefaultPath() {
  wchar_t buf[MAX_PATH * 4] = {};
  DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
  std::filesystem::path exe(std::wstring(buf, n));
  return exe.parent_path() / L"settings.ini";
}

bool Settings::Load(const std::filesystem::path& path) {
  if (!std::filesystem::exists(path)) {
    ApplyRuntimeDefaults();
    return false;
  }
  IniFile ini(path);
  Settings d;  // defaults

  archive.base_directory = ini.Get(L"archive", L"base_directory", d.archive.base_directory);
  archive.channel_id = ini.Get(L"archive", L"channel_id", d.archive.channel_id);
  archive.profile = static_cast<int>(ini.GetInt(L"archive", L"profile", d.archive.profile));
  archive.seek_time = ini.Get(L"archive", L"seek_time", d.archive.seek_time);
  archive.last_open_dir = ini.Get(L"archive", L"last_open_dir", d.archive.last_open_dir);
  archive.last_file = ini.Get(L"archive", L"last_file", d.archive.last_file);
  archive.gap_threshold_ms = static_cast<uint64_t>(ini.GetInt(L"archive", L"gap_threshold_ms", d.archive.gap_threshold_ms));
  archive.max_records = static_cast<uint64_t>(ini.GetInt(L"archive", L"max_records", d.archive.max_records));
  archive.hw_decode = ini.GetInt(L"archive", L"hw_decode", d.archive.hw_decode) != 0;

  const int url_mode = static_cast<int>(ini.GetInt(L"rtsp", L"url_mode", static_cast<int>(d.rtsp.url_mode)));
  rtsp.url_mode = (url_mode >= 0 && url_mode <= 1) ? static_cast<RtspUrlMode>(url_mode) : d.rtsp.url_mode;
  rtsp.urls = DecodeLines(ini.Get(L"rtsp", L"urls", EncodeLines(d.rtsp.urls)));
  rtsp.blaze_server = ini.Get(L"rtsp", L"blaze_server", d.rtsp.blaze_server);
  if (rtsp.blaze_server.empty())
    if (auto server = ParseBlazeServer(DecodeLines(ini.Get(L"rtsp", L"uuid_urls", ""))))
      rtsp.blaze_server = server->HostPort();
  rtsp.blaze_primary = ini.GetInt(L"rtsp", L"blaze_primary", d.rtsp.blaze_primary) != 0;
  rtsp.blaze_secondary = ini.GetInt(L"rtsp", L"blaze_secondary", d.rtsp.blaze_secondary) != 0;
  rtsp.blaze_ignore_cert = ini.GetInt(L"rtsp", L"blaze_ignore_cert", d.rtsp.blaze_ignore_cert) != 0;
  rtsp.channel_count = static_cast<int>(ini.GetInt(L"rtsp", L"channel_count", d.rtsp.channel_count));
  rtsp.port_start = static_cast<int>(ini.GetInt(L"rtsp", L"port_start", d.rtsp.port_start));
  rtsp.port_step = ini.GetInt(L"rtsp", L"port_step", d.rtsp.port_step) != 0;
  rtsp.device_start = static_cast<int>(ini.GetInt(L"rtsp", L"device_start", d.rtsp.device_start));
  rtsp.device_step = ini.GetInt(L"rtsp", L"device_step", d.rtsp.device_step) != 0;
  rtsp.uuids = DecodeLines(ini.Get(L"rtsp", L"uuids", EncodeLines(d.rtsp.uuids)));
  rtsp.timeout_sec = static_cast<int>(ini.GetInt(L"rtsp", L"timeout_sec", d.rtsp.timeout_sec));
  rtsp.user = ini.Get(L"rtsp", L"user", d.rtsp.user);
  rtsp.password_env = ini.Get(L"rtsp", L"password_env", d.rtsp.password_env);
  if (!IsEnvVarName(rtsp.password_env))
    rtsp.password_env = d.rtsp.password_env;  // not a variable name (e.g. the password typed in by mistake)
  rtsp.transport = static_cast<int>(ini.GetInt(L"rtsp", L"transport", d.rtsp.transport));
  if (rtsp.transport < 0 || rtsp.transport > 2)
    rtsp.transport = d.rtsp.transport;
  rtsp.playback = ini.GetInt(L"rtsp", L"playback", d.rtsp.playback) != 0;
  rtsp.playback_start = ini.Get(L"rtsp", L"playback_start", d.rtsp.playback_start);
  rtsp.playback_end = ini.Get(L"rtsp", L"playback_end", d.rtsp.playback_end);
  rtsp.playback_scale = ini.Get(L"rtsp", L"playback_scale", d.rtsp.playback_scale);
  rtsp.connects_per_sec = static_cast<int>(ini.GetInt(L"rtsp", L"connects_per_sec", d.rtsp.connects_per_sec));
  rtsp.max_concurrent_connects = static_cast<int>(ini.GetInt(L"rtsp", L"max_concurrent_connects", d.rtsp.max_concurrent_connects));
  rtsp.reconnect = ini.GetInt(L"rtsp", L"reconnect", d.rtsp.reconnect) != 0;
  rtsp.reconnect_delay_ms = static_cast<int>(ini.GetInt(L"rtsp", L"reconnect_delay_ms", d.rtsp.reconnect_delay_ms));
  ApplyRuntimeDefaults();
  return true;
}

bool Settings::Save(const std::filesystem::path& path) const {
  IniFile ini(path);
  bool ok = true;
  ok &= ini.Set(L"archive", L"base_directory", archive.base_directory);
  ini.Remove(L"archive", L"drives");  // drives are detected at start-up, never persisted
  ok &= ini.Set(L"archive", L"channel_id", archive.channel_id);
  ok &= ini.SetInt(L"archive", L"profile", archive.profile);
  ok &= ini.Set(L"archive", L"seek_time", archive.seek_time);
  ok &= ini.Set(L"archive", L"last_open_dir", archive.last_open_dir);
  ok &= ini.Set(L"archive", L"last_file", archive.last_file);
  ok &= ini.SetInt(L"archive", L"gap_threshold_ms", static_cast<int64_t>(archive.gap_threshold_ms));
  ok &= ini.SetInt(L"archive", L"max_records", static_cast<int64_t>(archive.max_records));
  ok &= ini.SetInt(L"archive", L"hw_decode", archive.hw_decode ? 1 : 0);

  for (const wchar_t* key : {L"url_template", L"server_ip", L"server_port", L"device_uuid", L"device_id_by_index", L"session_count",
                             L"begin_index", L"profile_mode", L"csv_path", L"csv_url_template", L"uuid_urls"})
    ini.Remove(L"rtsp", key);
  ok &= ini.SetInt(L"rtsp", L"url_mode", static_cast<int>(rtsp.url_mode));
  ok &= ini.Set(L"rtsp", L"urls", EncodeLines(rtsp.urls));
  ok &= ini.Set(L"rtsp", L"blaze_server", rtsp.blaze_server);
  ok &= ini.SetInt(L"rtsp", L"blaze_primary", rtsp.blaze_primary ? 1 : 0);
  ok &= ini.SetInt(L"rtsp", L"blaze_secondary", rtsp.blaze_secondary ? 1 : 0);
  ok &= ini.SetInt(L"rtsp", L"blaze_ignore_cert", rtsp.blaze_ignore_cert ? 1 : 0);
  ok &= ini.SetInt(L"rtsp", L"channel_count", rtsp.channel_count);
  ok &= ini.SetInt(L"rtsp", L"port_start", rtsp.port_start);
  ok &= ini.SetInt(L"rtsp", L"port_step", rtsp.port_step ? 1 : 0);
  ok &= ini.SetInt(L"rtsp", L"device_start", rtsp.device_start);
  ok &= ini.SetInt(L"rtsp", L"device_step", rtsp.device_step ? 1 : 0);
  ok &= ini.Set(L"rtsp", L"uuids", EncodeLines(rtsp.uuids));
  ok &= ini.SetInt(L"rtsp", L"timeout_sec", rtsp.timeout_sec);
  ok &= ini.Set(L"rtsp", L"user", rtsp.user);
  ok &= ini.Set(L"rtsp", L"password_env", rtsp.password_env);
  ok &= ini.SetInt(L"rtsp", L"transport", rtsp.transport);
  ok &= ini.SetInt(L"rtsp", L"playback", rtsp.playback ? 1 : 0);
  ok &= ini.Set(L"rtsp", L"playback_start", rtsp.playback_start);
  ok &= ini.Set(L"rtsp", L"playback_end", rtsp.playback_end);
  ok &= ini.Set(L"rtsp", L"playback_scale", rtsp.playback_scale);
  ok &= ini.SetInt(L"rtsp", L"connects_per_sec", rtsp.connects_per_sec);
  ok &= ini.SetInt(L"rtsp", L"max_concurrent_connects", rtsp.max_concurrent_connects);
  ok &= ini.SetInt(L"rtsp", L"reconnect", rtsp.reconnect ? 1 : 0);
  ok &= ini.SetInt(L"rtsp", L"reconnect_delay_ms", rtsp.reconnect_delay_ms);
  return ok;
}

}  // namespace tester

namespace tester {

std::vector<std::string> DetectArchiveDrives() {
  wchar_t sys[MAX_PATH] = {};
  DWORD n = GetEnvironmentVariableW(L"SystemDrive", sys, MAX_PATH);
  std::wstring system_drive = (n > 0 && n < MAX_PATH) ? std::wstring(sys, n) : L"C:";
  std::vector<std::string> drives;
  const DWORD mask = GetLogicalDrives();
  for (int i = 0; i < 26; ++i) {
    if (!(mask & (1u << i)))
      continue;
    const std::wstring letter = std::wstring(1, static_cast<wchar_t>(L'A' + i)) + L":";
    if (_wcsicmp(letter.c_str(), system_drive.c_str()) == 0)
      continue;
    if (GetDriveTypeW((letter + L"\\").c_str()) != DRIVE_FIXED)
      continue;  // skip removable, network, CD/DVD, RAM disks
    drives.push_back(WideToUtf8(letter));
  }
  return drives;
}

void Settings::ApplyRuntimeDefaults() {
  // Drives always come from this PC (not from settings.ini).
  archive.drives = DetectArchiveDrives();
}

}  // namespace tester
