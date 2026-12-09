#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <thread>

#include "test_helpers.h"
#include "tester/blaze_api.h"
#include "tester/rtsp_session.h"
#include "tester/rtsp_session_builder.h"
#include "tester/time_util.h"

using namespace tester;

TEST(BlazeApi, ParseServer) {
  auto s = ParseBlazeServer("55.101.66.163:8000");
  ASSERT_TRUE(s);
  EXPECT_EQ(s->host, "55.101.66.163");
  EXPECT_EQ(s->port, 8000);
  EXPECT_EQ(s->HostPort(), "55.101.66.163:8000");
  s = ParseBlazeServer(" https://admin@blaze.local:8443/api/v1/system ");
  ASSERT_TRUE(s);
  EXPECT_EQ(s->HostPort(), "blaze.local:8443");
  s = ParseBlazeServer("rtsp://{user}:{password}@10.1.2.3:8000/{chUUID}/primary");
  ASSERT_TRUE(s);
  EXPECT_EQ(s->HostPort(), "10.1.2.3:8000");
  s = ParseBlazeServer("10.0.0.1");
  ASSERT_TRUE(s);
  EXPECT_EQ(s->port, 8000);
  for (const char* bad : {"", "  ", "host:", "host:0", "host:70000", "host:80a", "a b:80", ":8000", "[::1]:8000"})
    EXPECT_FALSE(ParseBlazeServer(bad)) << bad;
}

TEST(BlazeApi, ErrorText) {
  EXPECT_EQ(BlazeErrorText(400, R"({"code":4010001,"message":"Token expired"})"), "HTTP 400: Token expired (code 4010001)");
  EXPECT_EQ(BlazeErrorText(400, R"({"code":4030000})"), "HTTP 400: code 4030000");
  EXPECT_EQ(BlazeErrorText(502, "Bad Gateway\r\n"), "HTTP 502: Bad Gateway");
  EXPECT_EQ(BlazeErrorText(404, ""), "HTTP 404");
  EXPECT_EQ(BlazeErrorCode(R"({"code":4010001,"message":"x"})"), 4010001);
  EXPECT_FALSE(BlazeErrorCode("<html></html>"));
  EXPECT_FALSE(BlazeErrorCode(R"({"code":"4010001"})"));
}

TEST(BlazeApi, ParseSystemInfo) {
  auto s = ParseSystemInfo(R"({"systemId":"x","systemName":"Lab","version":"2.3.0","supportedApiVersions":["v1","v2",3]})");
  ASSERT_TRUE(s);
  EXPECT_EQ(s->system_name, "Lab");
  EXPECT_EQ(s->version, "2.3.0");
  EXPECT_EQ(s->api_versions, (std::vector<std::string>{"v1", "v2"}));
  EXPECT_FALSE(ParseSystemInfo("not json"));
  EXPECT_FALSE(ParseSystemInfo("[]"));
}

TEST(BlazeApi, ParseAccessToken) {
  EXPECT_EQ(ParseAccessToken(R"({"accessToken":"abc","accessTokenExpiryPeriod":3600,"refreshToken":"r","isTemporary":false})"), "abc");
  EXPECT_FALSE(ParseAccessToken(R"({"accessToken":""})"));
  EXPECT_FALSE(ParseAccessToken("{}"));
  EXPECT_FALSE(ParseAccessToken("garbage"));
}

TEST(BlazeApi, ParseChannels) {
  const char* json = R"({"channels":[
    {"channelId":"b0000000-0000-4000-8000-000000000002","channelName":"Gate","channelIndex":2,"status":"NetworkError",
     "profiles":[{"type":"primary","width":1920,"height":1080},{"type":"secondary","width":640,"height":360}],
     "recording":{"recordingOption":{"mode":"Always"}}},
    {"channelId":"a0000000-0000-4000-8000-000000000001","channelName":"Lobby","channelIndex":1,"status":"Ok"},
    {"channelId":"c0000000-0000-4000-8000-000000000003","channelName":"Old","channelIndex":3,"deleted":true},
    {"channelName":"No id"},
    "junk"
  ]})";
  auto v = ParseChannels(json);
  ASSERT_TRUE(v);
  ASSERT_EQ(v->size(), 2u);
  EXPECT_EQ((*v)[0].name, "Lobby");
  EXPECT_EQ((*v)[0].index, 1);
  EXPECT_EQ((*v)[0].status, "Ok");
  EXPECT_EQ((*v)[0].recording_mode, "");
  EXPECT_EQ((*v)[1].id, "b0000000-0000-4000-8000-000000000002");
  EXPECT_EQ((*v)[1].recording_mode, "Always");
  EXPECT_EQ((*v)[1].profiles, (std::vector<std::string>{"primary", "secondary"}));
  EXPECT_TRUE(ParseChannels(R"({"channels":[]})")->empty());
  EXPECT_FALSE(ParseChannels(R"({"code":4030000,"message":"forbidden"})"));
  EXPECT_FALSE(ParseChannels(""));
}

TEST(BlazeApi, ParseTimeline) {
  auto t = ParseTimeline(R"({"oldest":1000,"latest":9000,"lastUpdated":9100,"overlap":0,"timelines":[
    {"startTime":5000,"endTime":6000,"updatedAt":1},{"startTime":1000,"endTime":2000,"updatedAt":1},{"startTime":1500,"endTime":2500}]})");
  ASSERT_TRUE(t);
  EXPECT_EQ(t->oldest_ms, 1000u);
  EXPECT_EQ(t->latest_ms, 9000u);
  EXPECT_EQ(t->ranges, (std::vector<RecordedRange>{{1000, 2500}, {5000, 6000}}));
  EXPECT_TRUE(t->error.empty());
  t = ParseTimeline("{ }");
  ASSERT_TRUE(t);
  EXPECT_TRUE(t->ranges.empty());
  EXPECT_FALSE(ParseTimeline("[]"));
  EXPECT_FALSE(ParseTimeline(""));
}

TEST(BlazeApi, UnreachableServerReportsTransportError) {
  BlazeClient c({"127.0.0.1", 1}, "admin", "x", true);
  EXPECT_FALSE(c.Connect());
  EXPECT_NE(c.Error().find("connect: "), std::string::npos) << c.Error();
}

namespace {

struct LiveBlaze {
  std::optional<BlazeServer> server;
  std::string user;
  std::string password;
};

LiveBlaze LiveBlazeFromEnv() {
  LiveBlaze l;
  l.server = ParseBlazeServer(testutil::Env("BLAZE_TEST_SERVER"));
  l.user = testutil::Env("BLAZE_TEST_USER");
  if (l.user.empty())
    l.user = "admin";
  l.password = ReadPasswordFromEnv("RTSP_TESTER_PASSWORD");
  return l;
}

constexpr uint64_t kLookBackMs = 30 * 24 * 3600 * 1000ull;

uint64_t Total(const std::vector<RecordedRange>& ranges) {
  uint64_t ms = 0;
  for (const auto& r : ranges)
    ms += r.end_ms - r.begin_ms;
  return ms;
}

}  // namespace

TEST(BlazeLive, ChannelsAndTimeline) {
  const LiveBlaze l = LiveBlazeFromEnv();
  if (!l.server || l.password.empty())
    GTEST_SKIP() << "set BLAZE_TEST_SERVER=host:port (and RTSP_TESTER_PASSWORD) to run this test";
  BlazeClient c(*l.server, l.user, l.password, true);
  ASSERT_TRUE(c.Connect()) << c.Error();
  auto channels = c.Channels();
  ASSERT_TRUE(channels) << c.Error();
  std::printf("  %s v%s, %s, %zu channel(s)\n", c.System().system_name.c_str(), c.System().version.c_str(), c.Https() ? "HTTPS" : "HTTP",
              channels->size());
  ASSERT_FALSE(channels->empty());
  const uint64_t now = NowEpochMs();
  std::vector<ChannelTimeline> timelines;
  for (size_t i = 0; i < channels->size() && i < 3; ++i) {
    const auto& ch = (*channels)[i];
    timelines.push_back(c.Timeline(ch.id, "primary", now - kLookBackMs, now));
    const auto& t = timelines.back();
    std::printf("  %s [%s, %s]: %zu range(s), %llu min recorded, %s ~ %s%s%s\n", ch.name.c_str(), ch.status.c_str(), ch.recording_mode.c_str(),
                t.ranges.size(), static_cast<unsigned long long>(Total(t.ranges) / 60000), FormatLocal(t.oldest_ms).c_str(),
                FormatLocal(t.latest_ms).c_str(), t.error.empty() ? "" : " - ", t.error.c_str());
    EXPECT_EQ(t.error, "");
  }
  std::printf("  recorded by all: %llu min\n", static_cast<unsigned long long>(Total(CommonRanges(timelines)) / 60000));
}

TEST(BlazeLive, PlaybackSessionReceivesVideo) {
  const LiveBlaze l = LiveBlazeFromEnv();
  if (!l.server || l.password.empty())
    GTEST_SKIP() << "set BLAZE_TEST_SERVER=host:port (and RTSP_TESTER_PASSWORD) to run this test";
  BlazeClient c(*l.server, l.user, l.password, true);
  ASSERT_TRUE(c.Connect()) << c.Error();
  auto channels = c.Channels();
  ASSERT_TRUE(channels) << c.Error();
  const uint64_t now = NowEpochMs();
  std::string channel_id;
  uint64_t start_ms = 0;
  for (const auto& ch : *channels) {
    if (ch.status != "Ok")
      continue;
    const auto t = c.Timeline(ch.id, "primary", now - kLookBackMs, now);
    for (auto it = t.ranges.rbegin(); it != t.ranges.rend() && channel_id.empty(); ++it)
      if (it->end_ms - it->begin_ms >= 60000 && it->end_ms + 120000 < now) {
        channel_id = ch.id;
        start_ms = it->begin_ms + 10000;
      }
    if (!channel_id.empty())
      break;
  }
  if (channel_id.empty())
    GTEST_SKIP() << "no channel with a finished recording of a minute or more in the last 30 days";

  RtspSettings s;
  s.url_mode = RtspUrlMode::Blaze;
  s.blaze_server = l.server->HostPort();
  s.user = l.user;
  s.uuids = channel_id;
  s.playback = true;
  s.playback_start = std::to_string(start_ms);
  ASSERT_EQ(ValidateRtspSettings(s), "");
  auto configs = BuildSessions(s, l.password);
  ASSERT_EQ(configs.size(), 1u);
  std::printf("  %s from %s\n", configs[0].display_url.c_str(), FormatLocal(start_ms).c_str());
  RtspSession session(configs[0]);
  ASSERT_TRUE(session.Connect()) << session.Snapshot().error;
  std::this_thread::sleep_for(std::chrono::seconds(5));
  const auto st = session.Snapshot();
  session.Close();
  std::printf("  %s %dx%d | %llu frames, %.1f fps, %.2f Mbps | replay frame %lld | connect %.0f ms, first frame %.0f ms\n", st.video_codec.c_str(),
              st.width, st.height, static_cast<unsigned long long>(st.video.frames), st.video.fps, st.video.mbps,
              static_cast<long long>(st.replay_frame_number), st.connect_ms, st.first_frame_ms);
  EXPECT_GT(st.video.frames, 0u);
}
