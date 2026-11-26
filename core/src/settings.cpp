#include "tester/settings.h"

#include <Windows.h>

#include <sstream>

#include "tester/time_util.h"

namespace tester {

namespace {

class IniFile {
 public:
  explicit IniFile(const std::filesystem::path& p) : path_(p.wstring()) {}

  std::string Get(const wchar_t* section, const wchar_t* key, const std::string& def) const {
    std::wstring buf(4096, L'\0');
    std::wstring wdef = Utf8ToWide(def);
    DWORD n = GetPrivateProfileStringW(section, key, wdef.c_str(), buf.data(), static_cast<DWORD>(buf.size()), path_.c_str());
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

}  // namespace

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

  rtsp.url_template = ini.Get(L"rtsp", L"url_template", d.rtsp.url_template);
  rtsp.server_ip = ini.Get(L"rtsp", L"server_ip", d.rtsp.server_ip);
  rtsp.server_port = static_cast<int>(ini.GetInt(L"rtsp", L"server_port", d.rtsp.server_port));
  rtsp.device_uuid = ini.Get(L"rtsp", L"device_uuid", d.rtsp.device_uuid);
  rtsp.device_id_by_index = ini.GetInt(L"rtsp", L"device_id_by_index", d.rtsp.device_id_by_index) != 0;
  rtsp.session_count = static_cast<int>(ini.GetInt(L"rtsp", L"session_count", d.rtsp.session_count));
  rtsp.begin_index = static_cast<int>(ini.GetInt(L"rtsp", L"begin_index", d.rtsp.begin_index));
  int mode = static_cast<int>(ini.GetInt(L"rtsp", L"profile_mode", static_cast<int>(d.rtsp.profile_mode)));
  rtsp.profile_mode = (mode >= 0 && mode <= 2) ? static_cast<RtspProfileMode>(mode) : d.rtsp.profile_mode;
  rtsp.csv_path = ini.Get(L"rtsp", L"csv_path", d.rtsp.csv_path);
  rtsp.csv_url_template = ini.Get(L"rtsp", L"csv_url_template", d.rtsp.csv_url_template);
  rtsp.timeout_sec = static_cast<int>(ini.GetInt(L"rtsp", L"timeout_sec", d.rtsp.timeout_sec));
  rtsp.user = ini.Get(L"rtsp", L"user", d.rtsp.user);
  rtsp.password_env = ini.Get(L"rtsp", L"password_env", d.rtsp.password_env);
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

  ok &= ini.Set(L"rtsp", L"url_template", rtsp.url_template);
  ok &= ini.Set(L"rtsp", L"server_ip", rtsp.server_ip);
  ok &= ini.SetInt(L"rtsp", L"server_port", rtsp.server_port);
  ok &= ini.Set(L"rtsp", L"device_uuid", rtsp.device_uuid);
  ok &= ini.SetInt(L"rtsp", L"device_id_by_index", rtsp.device_id_by_index ? 1 : 0);
  ok &= ini.SetInt(L"rtsp", L"session_count", rtsp.session_count);
  ok &= ini.SetInt(L"rtsp", L"begin_index", rtsp.begin_index);
  ok &= ini.SetInt(L"rtsp", L"profile_mode", static_cast<int>(rtsp.profile_mode));
  ok &= ini.Set(L"rtsp", L"csv_path", rtsp.csv_path);
  ok &= ini.Set(L"rtsp", L"csv_url_template", rtsp.csv_url_template);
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
