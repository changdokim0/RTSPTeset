#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <sstream>
#include <thread>

#include "test_helpers.h"
#include "tester/rtsp_load_test.h"
#include "tester/rtsp_session_builder.h"

using namespace tester;

TEST(RtspUrl, ExpandTemplate) {
  EXPECT_EQ(ExpandTemplate("rtsp://{ip}:{port}/{device}/{profile}", {{"ip", "10.0.0.1"}, {"port", "8000"}, {"device", "3"}, {"profile", "primary"}}),
            "rtsp://10.0.0.1:8000/3/primary");
  EXPECT_EQ(ExpandTemplate("a{unknown}b{", {{"x", "y"}}), "a{unknown}b{");
}

TEST(RtspUrl, MaskCredentials) {
  EXPECT_EQ(MaskCredentials("rtsp://admin:secret@10.0.0.1:554/x"), "rtsp://admin:***@10.0.0.1:554/x");
  EXPECT_EQ(MaskCredentials("rtsp://10.0.0.1:554/x@y"), "rtsp://10.0.0.1:554/x@y");
  EXPECT_EQ(MaskCredentials("rtsp://admin@10.0.0.1/x"), "rtsp://admin@10.0.0.1/x");
}

TEST(RtspUrl, StripCredentials) {
  EXPECT_EQ(StripCredentials("rtsp://admin:@10.0.0.1:554/x"), "rtsp://10.0.0.1:554/x");
  EXPECT_EQ(StripCredentials("rtsp://10.0.0.1:554/a@b"), "rtsp://10.0.0.1:554/a@b");
}

TEST(RtspUrl, ParseHostCsv) {
  std::istringstream in("# comment\n10.0.0.1,554\n\n 10.0.0.2 , 8554 ,extra\r\n10.0.0.3\n");
  auto hosts = ParseHostCsv(in);
  ASSERT_EQ(hosts.size(), 3u);
  EXPECT_EQ(hosts[0], (std::pair<std::string, std::string>{"10.0.0.1", "554"}));
  EXPECT_EQ(hosts[1], (std::pair<std::string, std::string>{"10.0.0.2", "8554"}));
  EXPECT_EQ(hosts[2], (std::pair<std::string, std::string>{"10.0.0.3", "554"}));
}

TEST(RtspSessions, TemplateByIndexBothProfiles) {
  RtspSettings s;
  s.server_ip = "192.168.0.10";
  s.server_port = 8000;
  s.session_count = 2;
  s.begin_index = 5;
  s.device_id_by_index = true;
  s.profile_mode = RtspProfileMode::Both;
  auto v = BuildTemplateSessions(s, "");
  ASSERT_EQ(v.size(), 4u);
  EXPECT_EQ(v[0].url, "rtsp://192.168.0.10:8000/5/primary");
  EXPECT_EQ(v[1].url, "rtsp://192.168.0.10:8000/5/secondary");
  EXPECT_EQ(v[3].url, "rtsp://192.168.0.10:8000/6/secondary");
  EXPECT_EQ(v[3].id, 3);
  EXPECT_EQ(v[2].label, "6 / primary");
}

TEST(RtspSessions, TemplateWithUuidAndCredentials) {
  RtspSettings s;
  s.url_template = "rtsp://{user}:{password}@{ip}:{port}/{device}/{profile}";
  s.device_id_by_index = false;
  s.device_uuid = "abc-uuid";
  s.session_count = 3;
  s.user = "admin";
  auto v = BuildTemplateSessions(s, "pw");
  ASSERT_EQ(v.size(), 3u);
  for (const auto& c : v) {
    EXPECT_EQ(c.url, "rtsp://admin:pw@127.0.0.1:8000/abc-uuid/primary");
    EXPECT_EQ(c.display_url, "rtsp://admin:***@127.0.0.1:8000/abc-uuid/primary");
  }
}

TEST(RtspSessions, CsvWithoutPasswordDropsCredentials) {
  RtspSettings s;
  auto v = BuildCsvSessions(s, {{"10.0.0.1", "554"}, {"10.0.0.2", "8554"}}, "");
  ASSERT_EQ(v.size(), 2u);
  EXPECT_EQ(v[0].url, "rtsp://10.0.0.1:554/0/profile2/media.smp");
  EXPECT_EQ(v[1].label, "10.0.0.2:8554");
  EXPECT_EQ(v[1].timeout_sec, s.timeout_sec);
}

TEST(RtspLoadTest, StartStopWithUnreachableHostDoesNotHang) {
  // 127.0.0.1:1 refuses connections immediately; the session must end in Failed.
  RtspLoadTest test;
  RtspSessionConfig c;
  c.id = 0;
  c.url = c.display_url = "rtsp://127.0.0.1:1/none";
  c.timeout_sec = 1;
  test.Start({c});
  for (int i = 0; i < 50; ++i) {
    auto snap = test.Snapshot();
    if (snap[0].state == SessionState::Failed)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  auto snap = test.Snapshot();
  ASSERT_EQ(snap.size(), 1u);
  EXPECT_EQ(snap[0].state, SessionState::Failed) << SessionStateName(snap[0].state);
  test.Stop();
  EXPECT_FALSE(test.Running());
}

TEST(RtspLoadTest, PacedReconnectingSessionsStopPromptly) {
  // Refused connections + reconnect: sessions keep retrying (Failed <-> Reconnecting), the
  // ramp-up spreads the first connects, and Stop() returns within a couple of seconds.
  RtspLoadTest test;
  std::vector<RtspSessionConfig> v(6);
  for (int i = 0; i < 6; ++i) {
    v[i].id = i;
    v[i].url = v[i].display_url = "rtsp://127.0.0.1:1/none";
    v[i].timeout_sec = 1;
  }
  RtspLoadOptions o;
  o.connects_per_sec = 10;
  o.max_concurrent_connects = 2;
  o.reconnect = true;
  o.reconnect_delay_ms = 100;
  test.Start(v, o);
  // A refused connect takes ~1 s on Windows (SYN retries), 2 at a time: all 6 start within ~4 s.
  auto all_started = [&] {
    for (const auto& s : test.Snapshot())
      if (s.state == SessionState::Waiting)
        return false;
    return true;
  };
  for (int i = 0; i < 80 && !all_started(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_TRUE(all_started());
  ASSERT_EQ(test.Snapshot().size(), 6u);
  const auto t0 = std::chrono::steady_clock::now();
  test.Stop();
  EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), 3.0);
  EXPECT_FALSE(test.Running());
  EXPECT_EQ(test.Snapshot().size(), 6u);  // results stay after Stop
  EXPECT_FALSE(test.History().empty());
}

// Real server: RTSP_TEST_URL=rtsp://... (credentials in the URL; the password may come from
// RTSP_TESTER_PASSWORD via {password}). Optional RTSP_TEST_TRANSPORT=0/1/2.
TEST(RtspLive, SessionReceivesVideo) {
  const std::string url_tmpl = testutil::Env("RTSP_TEST_URL");
  if (url_tmpl.empty())
    GTEST_SKIP() << "set RTSP_TEST_URL to run this test";
  RtspSessionConfig c;
  c.url = ExpandTemplate(url_tmpl, {{"password", ReadPasswordFromEnv("RTSP_TESTER_PASSWORD")}});
  c.display_url = MaskCredentials(c.url);
  c.timeout_sec = 5;
  const std::string tr = testutil::Env("RTSP_TEST_TRANSPORT");
  if (!tr.empty())
    c.transport = static_cast<RtspTransport>(std::stoi(tr));
  RtspSession s(c);
  ASSERT_TRUE(s.Connect()) << s.Snapshot().error;
  std::this_thread::sleep_for(std::chrono::seconds(3));
  const auto st = s.Snapshot();
  s.Close();
  std::printf("  %s %s %dx%d | %llu frames, %.1f fps, %.2f Mbps, key int %.0f ms, GOP %llu | RTP %llu pkts, lost %llu, reorder %llu | "
              "connect %.0f ms, first frame %.0f ms, jitter %.1f ms\n",
              RtspTransportName(c.transport), st.video_codec.c_str(), st.width, st.height, static_cast<unsigned long long>(st.video.frames),
              st.video.fps, st.video.mbps, st.video.key_interval_ms, static_cast<unsigned long long>(st.video.gop_frames),
              static_cast<unsigned long long>(st.rtp_packets), static_cast<unsigned long long>(st.rtp_lost),
              static_cast<unsigned long long>(st.rtp_reordered), st.connect_ms, st.first_frame_ms, st.video.jitter_ms);
  EXPECT_GT(st.video.frames, 0u);
  EXPECT_GT(st.rtp_packets, 0u);
}
