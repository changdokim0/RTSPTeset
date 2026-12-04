#pragma once
// Persistent tester settings (settings.ini next to the executable).
// Secrets are never stored here: RTSP passwords are read from an environment
// variable whose *name* is configurable (rtsp.password_env).

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace tester {

struct ArchiveSettings {
  // ReaderWorker::SetData() path, relative to each drive root.
  std::string base_directory;
  std::vector<std::string> drives;  // e.g. {"D:", "E:"}; detected from this PC at start-up, not saved
  std::string channel_id;           // session / channel UUID used for Seek
  int profile = 1;                  // MediaProfile::EProfile: 1 = primary, 2 = secondary, 3 = tertiary (no Auto)
  std::string seek_time;            // last time typed in the reader panel
  std::string last_open_dir;        // last folder used in the file dialog
  std::string last_file;            // last archive file opened
  uint64_t gap_threshold_ms = 1000;
  uint64_t max_records = 2'000'000;  // safety cap when loading a whole file
  bool hw_decode = true;
};

enum class RtspProfileMode { PrimaryOnly = 0, SecondaryOnly = 1, Both = 2 };

struct RtspSettings {
  // Template mode
  std::string url_template = "rtsp://{ip}:{port}/{device}/{profile}";
  std::string server_ip = "127.0.0.1";
  int server_port = 8000;
  std::string device_uuid;
  bool device_id_by_index = true;  // {device} = index instead of device_uuid
  int session_count = 1;
  int begin_index = 0;
  RtspProfileMode profile_mode = RtspProfileMode::PrimaryOnly;
  // CSV mode: each line "ip,port"
  std::string csv_path;
  std::string csv_url_template = "rtsp://{user}:{password}@{ip}:{port}/0/profile2/media.smp";
  // Common
  int timeout_sec = 5;
  std::string user = "admin";
  std::string password_env = "RTSP_TESTER_PASSWORD";
  int transport = 1;  // tester::RtspTransport: 0 UDP, 1 TCP (interleaved), 2 multicast
  // Playback (ONVIF replay) instead of live
  bool playback = false;
  std::string playback_start;  // epoch ms or "YYYY-MM-DD HH:MM:SS[Z]"
  std::string playback_end;    // empty: open ended
  std::string playback_scale = "1.0";
  // Load pacing / recovery
  int connects_per_sec = 0;  // 0: all at once
  int max_concurrent_connects = 32;
  bool reconnect = false;
  int reconnect_delay_ms = 3000;
};

struct Settings {
  ArchiveSettings archive;
  RtspSettings rtsp;

  static std::filesystem::path DefaultPath();  // <exe dir>\settings.ini
  // Loads saved values, then applies runtime defaults (archive drives are always detected).
  bool Load(const std::filesystem::path& path);
  void ApplyRuntimeDefaults();
  bool Save(const std::filesystem::path& path) const;
};

// Local fixed drives except the system drive (e.g. {"D:", "E:"}). Removable and network drives are
// left out: ArchiveManager searches every drive on each seek, and an offline share would stall it.
std::vector<std::string> DetectArchiveDrives();

std::vector<std::string> SplitList(const std::string& text, char sep = ',');
std::string JoinList(const std::vector<std::string>& items, char sep = ',');

}  // namespace tester
