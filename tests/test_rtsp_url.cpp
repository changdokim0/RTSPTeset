#include <gtest/gtest.h>

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>

#include "test_helpers.h"
#include "tester/frame_decoder.h"
#include "tester/live_player.h"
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

TEST(RtspSessions, NumberedPortFixedDeviceIncreasing) {
  RtspSettings s;
  s.urls = "rtsp://127.0.0.1:{port}/device/{device}/profile/primary\r\n\n  # off\nrtsp://127.0.0.1:{port}/device/{device}/profile/secondary\n";
  s.channel_count = 2;
  s.port_start = 30000;
  s.port_step = false;
  s.device_start = 150;
  s.device_step = true;
  ASSERT_EQ(ValidateRtspSettings(s), "");
  auto v = BuildSessions(s, "");
  ASSERT_EQ(v.size(), 4u);
  EXPECT_EQ(v[0].url, "rtsp://127.0.0.1:30000/device/150/profile/primary");
  EXPECT_EQ(v[1].url, "rtsp://127.0.0.1:30000/device/150/profile/secondary");
  EXPECT_EQ(v[2].url, "rtsp://127.0.0.1:30000/device/151/profile/primary");
  EXPECT_EQ(v[3].url, "rtsp://127.0.0.1:30000/device/151/profile/secondary");
  EXPECT_EQ(v[3].id, 3);
  EXPECT_EQ(v[2].label, "151 / primary");
}

TEST(RtspSessions, NumberedPortIncreasingDeviceFixed) {
  RtspSettings s;
  s.urls = "rtsp://127.0.0.1:{port}/device/{device}/profile/primary";
  s.channel_count = 3;
  s.port_start = 30000;
  s.port_step = true;
  s.device_start = 7;
  s.device_step = false;
  auto v = BuildSessions(s, "");
  ASSERT_EQ(v.size(), 3u);
  EXPECT_EQ(v[0].url, "rtsp://127.0.0.1:30000/device/7/profile/primary");
  EXPECT_EQ(v[2].url, "rtsp://127.0.0.1:30002/device/7/profile/primary");
}

TEST(RtspSessions, NumberedValidatesPortRange) {
  RtspSettings s;
  s.channel_count = 10;
  s.port_start = 65530;
  s.port_step = true;
  EXPECT_NE(ValidateRtspSettings(s), "");
  s.port_step = false;
  EXPECT_EQ(ValidateRtspSettings(s), "");
  s.urls = " \n# none\n";
  EXPECT_NE(ValidateRtspSettings(s), "");
}

TEST(RtspSessions, UuidListWithCredentials) {
  RtspSettings s;
  s.url_mode = RtspUrlMode::UuidList;
  s.uuid_urls = "rtsp://{user}:{password}@55.101.66.163:8000/{chUUID}/primary\nrtsp://{user}:{password}@55.101.66.163:8000/{chUUID}/secondary";
  s.uuids = "a8801fb1-e1b9-4c65-9f62-60566fd5fd80\nB8801FB1-E1B9-4C65-9F62-60566FD5FD81\n";
  s.user = "admin";
  ASSERT_EQ(ValidateRtspSettings(s), "");
  auto v = BuildSessions(s, "pw");
  ASSERT_EQ(v.size(), 4u);
  EXPECT_EQ(v[0].url, "rtsp://admin:pw@55.101.66.163:8000/a8801fb1-e1b9-4c65-9f62-60566fd5fd80/primary");
  EXPECT_EQ(v[0].display_url, "rtsp://admin:***@55.101.66.163:8000/a8801fb1-e1b9-4c65-9f62-60566fd5fd80/primary");
  EXPECT_EQ(v[3].url, "rtsp://admin:pw@55.101.66.163:8000/B8801FB1-E1B9-4C65-9F62-60566FD5FD81/secondary");
  EXPECT_EQ(v[1].label, "a8801fb1 / secondary");
  auto bare = BuildSessions(s, "");
  EXPECT_EQ(bare[0].url, "rtsp://55.101.66.163:8000/a8801fb1-e1b9-4c65-9f62-60566fd5fd80/primary");
}

TEST(RtspSessions, UuidListNeedsPlaceholderAndUuids) {
  RtspSettings s;
  s.url_mode = RtspUrlMode::UuidList;
  s.uuid_urls = "rtsp://55.101.66.163:8000/{chUUID}/primary";
  EXPECT_NE(ValidateRtspSettings(s), "");
  s.uuids = "a8801fb1-e1b9-4c65-9f62-60566fd5fd80";
  EXPECT_EQ(ValidateRtspSettings(s), "");
  s.uuid_urls = "rtsp://55.101.66.163:8000/fixed/primary";
  EXPECT_NE(ValidateRtspSettings(s), "");
}

TEST(RtspSessions, EachModeUsesItsOwnUrlList) {
  // Defaults: the two modes show different URL lists.
  RtspSettings s;
  s.device_start = 706;
  s.uuids = "a8801fb1-e1b9-4c65-9f62-60566fd5fd80";
  s.url_mode = RtspUrlMode::Numbered;
  ASSERT_EQ(ValidateRtspSettings(s), "");
  EXPECT_EQ(BuildSessions(s, "")[0].url, "rtsp://127.0.0.1:30000/device/706/profile/primary");
  s.url_mode = RtspUrlMode::UuidList;
  ASSERT_EQ(ValidateRtspSettings(s), "");
  EXPECT_EQ(BuildSessions(s, "")[0].url, "rtsp://55.101.66.163:8000/a8801fb1-e1b9-4c65-9f62-60566fd5fd80/primary");
  s.user = "test";
  EXPECT_EQ(BuildSessions(s, "pw")[0].url, "rtsp://test:pw@55.101.66.163:8000/a8801fb1-e1b9-4c65-9f62-60566fd5fd80/primary");
}

TEST(RtspSessions, PasswordSetWithSetxIsSeenWithoutRestart) {
  // setx only writes HKCU\Environment; this process's environment block never gets the value.
  const char* name = "RTSP_TESTER_UNIT_TEST_PASSWORD";
  ASSERT_EQ(GetEnvironmentVariableA(name, nullptr, 0), 0u);
  ASSERT_EQ(RegSetKeyValueA(HKEY_CURRENT_USER, "Environment", name, REG_SZ, "pw[[[", 6), ERROR_SUCCESS);
  EXPECT_EQ(ReadPasswordFromEnv(name), "pw[[[");
  RegDeleteKeyValueA(HKEY_CURRENT_USER, "Environment", name);
  EXPECT_EQ(ReadPasswordFromEnv(name), "");
  EXPECT_EQ(ReadPasswordFromEnv(""), "");
}

TEST(RtspSessions, PasswordSavedFromTheAppIsReadBack) {
  const char* name = "RTSP_TESTER_UNIT_TEST_PASSWORD";
  SetEnvironmentVariableA(name, "inherited");  // an older value this process started with
  ASSERT_TRUE(SavePasswordToEnv(name, "123abc[[["));
  EXPECT_EQ(ReadPasswordFromEnv(name), "123abc[[[");  // the saved value wins
  ASSERT_TRUE(SavePasswordToEnv(name, ""));          // Clear
  EXPECT_EQ(ReadPasswordFromEnv(name), "");
  EXPECT_TRUE(SavePasswordToEnv(name, ""));  // clearing twice is fine
  EXPECT_FALSE(SavePasswordToEnv("123abc[[[", "pw"));  // a password typed into the name field
  EXPECT_EQ(ReadPasswordFromEnv("123abc[[["), "");
}

TEST(RtspSessions, ParseUuidsFromCsv) {
  const std::string csv =
      "\xEF\xBB\xBF" "a8801fb1-e1b9-4c65-9f62-60566fd5fd80,cam0\r\n"
      "name,channelUUID,ip\r\n"
      "cam1,b8801fb1-e1b9-4c65-9f62-60566fd5fd81,10.0.0.1\r\n"
      "\r\n"
      "\"c8801fb1-e1b9-4c65-9f62-60566fd5fd82\";cam2\n"
      "cam3,not-a-uuid\n"
      "d8801fb1-e1b9-4c65-9f62-60566fd5fd83\t10.0.0.4\n";
  auto v = ParseUuids(csv);
  ASSERT_EQ(v.size(), 4u);
  EXPECT_EQ(v[0], "a8801fb1-e1b9-4c65-9f62-60566fd5fd80");
  EXPECT_EQ(v[1], "b8801fb1-e1b9-4c65-9f62-60566fd5fd81");
  EXPECT_EQ(v[2], "c8801fb1-e1b9-4c65-9f62-60566fd5fd82");
  EXPECT_EQ(v[3], "d8801fb1-e1b9-4c65-9f62-60566fd5fd83");
}

TEST(RtspSessions, ParseLogChannelUuids) {
  const std::string log =
      "[info] (1) [device_requester.cc:539] KeepAlive uuid[00000000-0000-4000-8000-000000000001] status[Ok]\r\n\r\n"
      "[info] (1) [rtsp_session.cc:57] Create Rtsp Session ID:[00000000-0000-4000-8000-000000000002]\r\n"
      "[info] (1) [rtsp_session.cc:354] [RTSP REQUEST][ID:00000000-0000-4000-8000-000000000003]\r\n"
      "[info] (1) [media_application.cc:3560] SEND CHANNEL MOTION EVENT ========= ch[11111111-0000-4000-8000-00000000000a] motion[END]\r\n"
      "[info] (1) [device_service_sunapi.cc:11517] GetWiseAIEventsCapabilities, Channel ID : 22222222-0000-4000-8000-00000000000b\r\n"
      "[info] (1) [rtsp_stream.cc:210] Rtsp Client Open. Channel UUID: 33333333-0000-4000-8000-00000000000C Profile: primary\r\n"
      "[error] (1) [live_source_server_time.cc:97] Calibrate Error. Channel[44444444-0000-4000-8000-00000000000d] Profile[primary]\r\n"
      "{\"channelId\":\"55555555-0000-4000-8000-00000000000e\"}\n"
      "[info] (1) [media_application.cc:3560] ch[11111111-0000-4000-8000-00000000000A] motion[START]\n"
      "[info] (1) search[66666666-0000-4000-8000-00000000000f]\n"
      "[info] (1) ch[77777777-0000-4000-8000-0000000000001]\n";
  EXPECT_EQ(ParseLogChannelUuids(log), (std::vector<std::string>{
                                           "11111111-0000-4000-8000-00000000000a",
                                           "22222222-0000-4000-8000-00000000000b",
                                           "33333333-0000-4000-8000-00000000000C",
                                           "44444444-0000-4000-8000-00000000000d",
                                           "55555555-0000-4000-8000-00000000000e",
                                       }));
}

TEST(RtspSessions, MaxCountLimitsBuild) {
  RtspSettings s;
  s.channel_count = 4096;
  s.urls = "rtsp://h/{device}/a\nrtsp://h/{device}/b";
  EXPECT_EQ(BuildSessions(s, "", 3).size(), 3u);
  EXPECT_EQ(BuildSessions(s, "").size(), 8192u);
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

namespace {
RtspSessionConfig LiveConfig(const std::string& url_tmpl) {
  RtspSessionConfig c;
  c.url = ExpandTemplate(url_tmpl, {{"password", ReadPasswordFromEnv("RTSP_TESTER_PASSWORD")}});
  c.display_url = MaskCredentials(c.url);
  const std::string tr = testutil::Env("RTSP_TEST_TRANSPORT");
  if (!tr.empty())
    c.transport = static_cast<RtspTransport>(std::stoi(tr));
  return c;
}
}  // namespace

// The live preview path: whole pictures from the session, decoded in order, one picture each.
TEST(RtspLive, LiveFeedDecodesEveryPicture) {
  const std::string url_tmpl = testutil::Env("RTSP_TEST_URL");
  if (url_tmpl.empty())
    GTEST_SKIP() << "set RTSP_TEST_URL to run this test";
  RtspSession s(LiveConfig(url_tmpl));
  ASSERT_TRUE(s.Connect()) << s.Snapshot().error;
  auto feed = std::make_shared<LiveFeed>();
  s.SetLiveFeed(feed);
  LivePlayer player;
  player.SetMode(DecodeMode::Software, nullptr);
  player.Attach(feed);
  std::vector<LivePlayer::Picture> pictures;
  const auto t0 = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(6)) {
    while (auto p = player.Take())
      pictures.push_back(std::move(*p));
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  const auto st = player.GetStats();  // before Close(): Close() ends the feed
  s.Close();
  const auto session = s.Snapshot();
  std::printf("  %s: %zu picture(s) decoded, %.1f ms each, errors %llu, feed pushed %llu dropped %llu | session %.1f fps\n",
              session.video_codec.c_str(), pictures.size(), st.avg_decode_ms, static_cast<unsigned long long>(st.decode_errors),
              static_cast<unsigned long long>(st.feed.pushed), static_cast<unsigned long long>(st.feed.dropped), session.video.fps);
  ASSERT_GT(pictures.size(), 10u);
  EXPECT_EQ(st.decode_errors, 0u);
  EXPECT_GT(pictures.front().frame->width, 0);
  // One decoded picture per picture queued (the ones before the first key picture are dropped).
  EXPECT_NEAR(static_cast<double>(st.feed.pushed - st.feed.dropped), static_cast<double>(st.decoded), 2.0);
  for (size_t i = 1; i < pictures.size(); ++i)
    ASSERT_GT(pictures[i].frame->timestamp_ms, pictures[i - 1].frame->timestamp_ms) << "picture " << i;
}

// Clicking a session mid-stream (the UI attaches a feed to a running session): the first picture is
// the next key picture, decoded right away - waiting longer than one key interval means a key
// picture was lost or could not be decoded.
TEST(RtspLive, PreviewStartsAtTheNextKeyPicture) {
  const std::string url_tmpl = testutil::Env("RTSP_TEST_URL");
  if (url_tmpl.empty())
    GTEST_SKIP() << "set RTSP_TEST_URL to run this test";
  using Clock = std::chrono::steady_clock;
  auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
  RtspSession s(LiveConfig(url_tmpl));
  ASSERT_TRUE(s.Connect()) << s.Snapshot().error;
  LivePlayer player;
  player.SetMode(DecodeMode::Hardware, nullptr);
  std::this_thread::sleep_for(std::chrono::seconds(3));  // a key interval is known by now
  for (int trial = 0; trial < 5; ++trial) {
    std::this_thread::sleep_for(std::chrono::milliseconds(300 + 370 * trial));  // land at different points of the GOP
    const double key_interval = s.Snapshot().video.key_interval_ms;
    auto feed = std::make_shared<LiveFeed>();
    const auto t_click = Clock::now();
    s.SetLiveFeed(feed);  // the order RtspPanel::StartLive uses
    player.Attach(feed);
    std::optional<LivePlayer::Picture> first;
    while (!first && Clock::now() - t_click < std::chrono::seconds(8)) {
      first = player.Take();
      if (!first)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto t_shown = Clock::now();
    const auto st = player.GetStats();
    ASSERT_TRUE(first) << "no picture in 8 s, decode errors " << st.decode_errors << " " << st.status;
    const double key_wait = ms(first->arrival - t_click), decode = ms(t_shown - first->arrival);
    std::printf("  trial %d: key interval %.0f ms | waited for key %.0f ms, then decoded in %.0f ms (total %.0f ms) | %s, errors %llu, "
                "feed pushed %llu dropped %llu\n",
                trial, key_interval, key_wait, decode, ms(t_shown - t_click), st.hardware ? "HW" : "SW",
                static_cast<unsigned long long>(st.decode_errors), static_cast<unsigned long long>(st.feed.pushed),
                static_cast<unsigned long long>(st.feed.dropped));
    EXPECT_EQ(st.decode_errors, 0u) << st.status;
    EXPECT_LT(key_wait, key_interval + 200) << "a key picture was skipped";
    EXPECT_LT(decode, 300.0);
    feed->Close();
    player.Attach(nullptr);
  }
  s.Close();
}

// The FPS column of a steady stream must not move: sampled every 250 ms (like the UI) for 20 s after
// the first whole-GOP window.
TEST(RtspLive, FpsDoesNotMove) {
  const std::string url_tmpl = testutil::Env("RTSP_TEST_URL");
  if (url_tmpl.empty())
    GTEST_SKIP() << "set RTSP_TEST_URL to run this test";
  RtspSession s(LiveConfig(url_tmpl));
  ASSERT_TRUE(s.Connect()) << s.Snapshot().error;
  std::this_thread::sleep_for(std::chrono::seconds(8));
  std::vector<double> fps, mbps;
  for (int i = 0; i < 80; ++i) {
    const auto st = s.Snapshot();
    fps.push_back(st.video.fps);
    mbps.push_back(st.video.mbps);
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
  }
  const auto st = s.Snapshot();
  s.Close();
  const auto [fps_lo, fps_hi] = std::minmax_element(fps.begin(), fps.end());
  const auto [mbps_lo, mbps_hi] = std::minmax_element(mbps.begin(), mbps.end());
  std::printf("  %s: fps %.3f .. %.3f, Mbps %.3f .. %.3f, window %.0f ms, GOP %llu, key int %.0f ms, %llu frames\n", st.video_codec.c_str(),
              *fps_lo, *fps_hi, *mbps_lo, *mbps_hi, st.video.rate_window_ms, static_cast<unsigned long long>(st.video.gop_frames),
              st.video.key_interval_ms, static_cast<unsigned long long>(st.video.frames));
  EXPECT_GT(*fps_lo, 0.0);
  EXPECT_LT(*fps_hi - *fps_lo, 0.1);
}
