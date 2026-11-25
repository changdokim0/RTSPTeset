#include <gtest/gtest.h>

#include <Windows.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>

#include "tester/settings.h"

using namespace tester;

TEST(Settings, SplitAndJoin) {
  EXPECT_EQ(SplitList(" E: , F:,,G: "), (std::vector<std::string>{"E:", "F:", "G:"}));
  EXPECT_EQ(JoinList({"E:", "F:"}), "E:,F:");
  EXPECT_TRUE(SplitList("").empty());
}

TEST(Settings, RoundTrip) {
  auto path = std::filesystem::temp_directory_path() / L"rtsp_tester_settings_test.ini";
  std::filesystem::remove(path);

  Settings a;
  a.archive.base_directory = "/Hanwha Vision/BLAZE server/Archive/녹화";
  a.archive.drives = {"E:", "F:"};
  a.archive.channel_id = "2524ebae-0174-45e4-9ed6-bf4fdeb7c0a6";
  a.archive.profile = 2;
  a.archive.gap_threshold_ms = 2500;
  a.archive.hw_decode = false;
  a.rtsp.server_ip = "10.1.2.3";
  a.rtsp.server_port = 8554;
  a.rtsp.session_count = 64;
  a.rtsp.profile_mode = RtspProfileMode::Both;
  a.rtsp.url_template = "rtsp://{ip}:{port}/x/{device}";
  ASSERT_TRUE(a.Save(path));

  Settings b;
  ASSERT_TRUE(b.Load(path));
  EXPECT_EQ(b.archive.base_directory, a.archive.base_directory);
  EXPECT_EQ(b.archive.drives, DetectArchiveDrives());  // drives are not persisted
  EXPECT_EQ(b.archive.channel_id, a.archive.channel_id);
  EXPECT_EQ(b.archive.profile, 2);
  EXPECT_EQ(b.archive.gap_threshold_ms, 2500u);
  EXPECT_FALSE(b.archive.hw_decode);
  EXPECT_EQ(b.rtsp.server_ip, "10.1.2.3");
  EXPECT_EQ(b.rtsp.server_port, 8554);
  EXPECT_EQ(b.rtsp.session_count, 64);
  EXPECT_EQ(b.rtsp.profile_mode, RtspProfileMode::Both);
  EXPECT_EQ(b.rtsp.url_template, a.rtsp.url_template);
  std::filesystem::remove(path);
}

TEST(Settings, MissingFileKeepsDefaults) {
  Settings s;
  EXPECT_FALSE(s.Load(std::filesystem::temp_directory_path() / L"does_not_exist_rtsp_tester.ini"));
  EXPECT_EQ(s.rtsp.server_port, 8000);
}

TEST(Settings, DetectArchiveDrivesSkipsSystemAndNonFixed) {
  const auto drives = DetectArchiveDrives();
  char sys[16] = {};
  size_t n = 0;
  getenv_s(&n, sys, sizeof(sys), "SystemDrive");
  const std::string system_drive = n > 1 ? sys : "C:";
  for (const auto& d : drives) {
    EXPECT_EQ(d.size(), 2u) << d;
    EXPECT_NE(_stricmp(d.c_str(), system_drive.c_str()), 0) << "system drive included";
    EXPECT_EQ(GetDriveTypeA((d + "\\").c_str()), static_cast<UINT>(DRIVE_FIXED)) << d;
  }
  std::cout << "  detected: " << JoinList(drives) << "\n";
}

TEST(Settings, DrivesAreDetectedNotPersisted) {
  auto path = std::filesystem::temp_directory_path() / L"rtsp_tester_settings_drives.ini";
  std::filesystem::remove(path);
  // An old settings.ini that still has a drives entry: it is ignored on load and removed on save.
  ASSERT_TRUE(WritePrivateProfileStringW(L"archive", L"drives", L"Q:,R:", path.wstring().c_str()));
  Settings b;
  ASSERT_TRUE(b.Load(path));
  EXPECT_EQ(b.archive.drives, DetectArchiveDrives());
  b.archive.drives = {"Q:"};  // edited during the session
  ASSERT_TRUE(b.Save(path));
  wchar_t buf[64] = {};
  GetPrivateProfileStringW(L"archive", L"drives", L"<none>", buf, 64, path.wstring().c_str());
  EXPECT_STREQ(buf, L"<none>");
  std::filesystem::remove(path);
}
