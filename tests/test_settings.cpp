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
  a.rtsp.url_mode = RtspUrlMode::Blaze;
  a.rtsp.urls = "rtsp://10.1.2.3:{port}/device/{device}/profile/primary";
  a.rtsp.blaze_server = "10.1.2.3:8000";
  a.rtsp.blaze_primary = false;
  a.rtsp.blaze_secondary = true;
  a.rtsp.blaze_ignore_cert = false;
  a.rtsp.channel_count = 64;
  a.rtsp.port_start = 8554;
  a.rtsp.port_step = true;
  a.rtsp.device_start = 9;
  a.rtsp.device_step = false;
  for (int i = 0; i < 300; ++i)
    a.rtsp.uuids += "a8801fb1-e1b9-4c65-9f62-60566fd5fd80\n";
  ASSERT_TRUE(a.Save(path));

  Settings b;
  ASSERT_TRUE(b.Load(path));
  EXPECT_EQ(b.archive.base_directory, a.archive.base_directory);
  EXPECT_EQ(b.archive.drives, DetectArchiveDrives());  // drives are not persisted
  EXPECT_EQ(b.archive.channel_id, a.archive.channel_id);
  EXPECT_EQ(b.archive.profile, 2);
  EXPECT_EQ(b.archive.gap_threshold_ms, 2500u);
  EXPECT_FALSE(b.archive.hw_decode);
  EXPECT_EQ(b.rtsp.url_mode, RtspUrlMode::Blaze);
  EXPECT_EQ(b.rtsp.urls, a.rtsp.urls);
  EXPECT_EQ(b.rtsp.blaze_server, "10.1.2.3:8000");
  EXPECT_FALSE(b.rtsp.blaze_primary);
  EXPECT_TRUE(b.rtsp.blaze_secondary);
  EXPECT_FALSE(b.rtsp.blaze_ignore_cert);
  EXPECT_EQ(b.rtsp.channel_count, 64);
  EXPECT_EQ(b.rtsp.port_start, 8554);
  EXPECT_TRUE(b.rtsp.port_step);
  EXPECT_EQ(b.rtsp.device_start, 9);
  EXPECT_FALSE(b.rtsp.device_step);
  EXPECT_EQ(b.rtsp.uuids, a.rtsp.uuids);
  std::filesystem::remove(path);
}

TEST(Settings, MissingFileKeepsDefaults) {
  Settings s;
  EXPECT_FALSE(s.Load(std::filesystem::temp_directory_path() / L"does_not_exist_rtsp_tester.ini"));
  EXPECT_EQ(s.rtsp.port_start, 30000);
  EXPECT_EQ(s.rtsp.urls, kNumberedUrlExample);
  EXPECT_EQ(s.rtsp.blaze_server, "");
  EXPECT_TRUE(s.rtsp.blaze_primary);
  EXPECT_FALSE(s.rtsp.blaze_secondary);
  EXPECT_TRUE(s.rtsp.blaze_ignore_cert);
}

TEST(Settings, EnvVarName) {
  EXPECT_TRUE(IsEnvVarName("RTSP_TESTER_PASSWORD"));
  EXPECT_TRUE(IsEnvVarName("_pw2"));
  EXPECT_FALSE(IsEnvVarName(""));
  EXPECT_FALSE(IsEnvVarName("2PW"));
  EXPECT_FALSE(IsEnvVarName("123abc[[["));
  EXPECT_FALSE(IsEnvVarName("MY PW"));
}

TEST(Settings, PasswordInTheEnvVarFieldIsNotKept) {
  auto path = std::filesystem::temp_directory_path() / L"rtsp_tester_settings_password_env.ini";
  std::filesystem::remove(path);
  ASSERT_TRUE(WritePrivateProfileStringW(L"rtsp", L"password_env", L"123abc[[[", path.wstring().c_str()));
  Settings s;
  ASSERT_TRUE(s.Load(path));
  EXPECT_EQ(s.rtsp.password_env, "RTSP_TESTER_PASSWORD");
  std::filesystem::remove(path);
}

TEST(Settings, OldUuidUrlListGivesTheBlazeServer) {
  auto path = std::filesystem::temp_directory_path() / L"rtsp_tester_settings_old_uuid_urls.ini";
  std::filesystem::remove(path);
  ASSERT_TRUE(WritePrivateProfileStringW(L"rtsp", L"uuid_urls", L"rtsp://{user}:{password}@10.1.2.3:8000/{chUUID}/primary",
                                         path.wstring().c_str()));
  Settings s;
  ASSERT_TRUE(s.Load(path));
  EXPECT_EQ(s.rtsp.blaze_server, "10.1.2.3:8000");
  ASSERT_TRUE(s.Save(path));
  wchar_t buf[64] = {};
  GetPrivateProfileStringW(L"rtsp", L"uuid_urls", L"gone", buf, 64, path.wstring().c_str());
  EXPECT_STREQ(buf, L"gone");
  std::filesystem::remove(path);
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
