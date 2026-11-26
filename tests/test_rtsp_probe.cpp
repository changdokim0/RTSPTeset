// RTSP measurement building blocks (tester/rtsp_probe.h), CSV export and session building.
#include <gtest/gtest.h>

#include <sstream>

#include "tester/rtsp_load_test.h"
#include "tester/rtsp_probe.h"
#include "tester/rtsp_session_builder.h"

using namespace tester;

// ---------------------------------------------------------------- RTP header

TEST(RtpHeader, ParsesFixedHeader) {
  const uint8_t pkt[] = {0x80, 0xE0, 0x12, 0x34, 0x00, 0x01, 0x02, 0x03, 0xDE, 0xAD, 0xBE, 0xEF, 0x65};
  auto h = ParseRtpHeader(pkt, sizeof(pkt));
  ASSERT_TRUE(h);
  EXPECT_TRUE(h->marker);
  EXPECT_EQ(h->payload_type, 96);
  EXPECT_EQ(h->sequence, 0x1234);
  EXPECT_EQ(h->timestamp, 0x00010203u);
  EXPECT_EQ(h->ssrc, 0xDEADBEEFu);
}

TEST(RtpHeader, RejectsShortOrWrongVersion) {
  const uint8_t v1[12] = {0x40};
  EXPECT_FALSE(ParseRtpHeader(v1, sizeof(v1)));
  const uint8_t shortpkt[8] = {0x80};
  EXPECT_FALSE(ParseRtpHeader(shortpkt, sizeof(shortpkt)));
  EXPECT_FALSE(ParseRtpHeader(nullptr, 12));
}

// ---------------------------------------------------------------- sequence tracking

TEST(RtpSequence, InOrderAcrossWrap) {
  RtpSequenceTracker t;
  for (uint32_t s = 65530; s < 65530 + 12; ++s)
    t.Add(static_cast<uint16_t>(s));
  EXPECT_EQ(t.received, 12u);
  EXPECT_EQ(t.lost, 0u);
  EXPECT_EQ(t.reordered, 0u);
}

TEST(RtpSequence, CountsLossAcrossWrap) {
  RtpSequenceTracker t;
  t.Add(65534);
  t.Add(65535);
  t.Add(2);  // 0 and 1 missing
  EXPECT_EQ(t.lost, 2u);
  EXPECT_NEAR(t.LossRate(), 2.0 / 5.0, 1e-9);
}

TEST(RtpSequence, LatePacketMovesFromLostToReordered) {
  RtpSequenceTracker t;
  t.Add(10);
  t.Add(12);  // 11 lost so far
  EXPECT_EQ(t.lost, 1u);
  t.Add(11);  // ...arrives late
  EXPECT_EQ(t.lost, 0u);
  EXPECT_EQ(t.reordered, 1u);
  t.Add(12);
  EXPECT_EQ(t.duplicates, 1u);
}

TEST(RtpSequence, LargeJumpIsResyncNotLoss) {
  RtpSequenceTracker t;
  t.Add(100);
  t.Add(40000);
  t.Add(40001);
  EXPECT_EQ(t.resyncs, 1u);
  EXPECT_EQ(t.lost, 0u);
}

TEST(RtpSequence, RebaseKeepsTotals) {
  RtpSequenceTracker t;
  t.Add(1);
  t.Add(3);
  t.Rebase();  // reconnect: numbering restarts anywhere
  t.Add(50000);
  t.Add(50001);
  EXPECT_EQ(t.lost, 1u);
  EXPECT_EQ(t.resyncs, 0u);
  EXPECT_EQ(t.received, 4u);
}

// ---------------------------------------------------------------- key frames

TEST(KeyFrame, H264IdrAndSps) {
  const uint8_t idr[] = {0, 0, 0, 1, 0x65, 0x88};
  const uint8_t sps_pps_idr[] = {0, 0, 0, 1, 0x67, 0x42, 0, 0, 1, 0x68, 0xCE, 0, 0, 1, 0x65};
  const uint8_t p_slice[] = {0, 0, 0, 1, 0x41, 0x9A};
  EXPECT_TRUE(IsKeyFrame("H264", idr, sizeof(idr)));
  EXPECT_TRUE(IsKeyFrame("H264", sps_pps_idr, sizeof(sps_pps_idr)));
  EXPECT_FALSE(IsKeyFrame("H264", p_slice, sizeof(p_slice)));
  const uint8_t bare_idr[] = {0x65, 0x88};  // no start code
  EXPECT_TRUE(IsKeyFrame("H264", bare_idr, sizeof(bare_idr)));
}

TEST(KeyFrame, H265IrapAndVps) {
  const uint8_t vps[] = {0, 0, 1, 0x40, 0x01};       // type 32
  const uint8_t idr_w_radl[] = {0, 0, 1, 0x26, 0x01};  // type 19
  const uint8_t trail_r[] = {0, 0, 1, 0x02, 0x01};     // type 1
  EXPECT_TRUE(IsKeyFrame("H265", vps, sizeof(vps)));
  EXPECT_TRUE(IsKeyFrame("H265", idr_w_radl, sizeof(idr_w_radl)));
  EXPECT_FALSE(IsKeyFrame("H265", trail_r, sizeof(trail_r)));
}

TEST(KeyFrame, JpegAlwaysUnknownNever) {
  const uint8_t any[] = {0xFF, 0xD8};
  EXPECT_TRUE(IsKeyFrame("JPEG", any, sizeof(any)));
  EXPECT_FALSE(IsKeyFrame("MP4V-ES", any, sizeof(any)));
  EXPECT_FALSE(IsKeyFrame("H264", nullptr, 0));
}

// ---------------------------------------------------------------- frame statistics

TEST(FrameProbe, RatesGopAndJitter) {
  FrameProbe p;
  // 30 fps for 2 s, 12500 bytes per frame (3 Mbps), key frame every 15 frames, arrival exact.
  for (int i = 0; i < 61; ++i)
    p.Add(i * 1000.0 / 30.0, i * 100 / 3, 12500, i % 15 == 0);
  const auto& s = p.Stats();
  EXPECT_EQ(s.frames, 61u);
  EXPECT_NEAR(s.fps, 30.0, 1.0);
  EXPECT_NEAR(s.mbps, 3.0, 0.15);
  EXPECT_EQ(s.key_frames, 5u);
  EXPECT_EQ(s.gop_frames, 15u);
  EXPECT_NEAR(s.key_interval_ms, 500.0, 1.0);
  EXPECT_LT(s.jitter_ms, 1.0);
  EXPECT_EQ(s.ts_gaps, 0u);
  EXPECT_EQ(s.ts_backwards, 0u);
}

TEST(FrameProbe, TimestampGapsBackwardsAndStall) {
  FrameProbe p;
  p.Add(0, 1000, 100, true);
  p.Add(40, 1040, 100, false);
  p.Add(80, 5000, 100, false);  // +3960 ms: gap
  p.Add(120, 4900, 100, false);  // backwards
  EXPECT_EQ(p.Stats().ts_gaps, 1u);
  EXPECT_EQ(p.Stats().ts_backwards, 1u);
  for (int i = 0; i < 40; ++i)
    p.Add(160 + i * 40.0, 4940 + i * 40, 100, false);
  EXPECT_GT(p.Stats().fps, 0.0);
  EXPECT_EQ(p.StatsAt(160 + 40 * 40.0 + 5000).fps, 0.0);  // no frames for 5 s
}

TEST(FrameProbe, RebaseAvoidsFalseGap) {
  FrameProbe p;
  p.Add(0, 1000, 10, true);
  p.Rebase();  // reconnect: media clock starts elsewhere
  p.Add(5000, 90000000, 10, true);
  EXPECT_EQ(p.Stats().ts_gaps, 0u);
  EXPECT_EQ(p.Stats().frames, 2u);
}

// ---------------------------------------------------------------- pacing / time

TEST(ConnectsAllowed, RateAndConcurrency) {
  EXPECT_EQ(ConnectsAllowed(0.0, 0, 0, 0, 0), INT_MAX);  // unlimited
  EXPECT_EQ(ConnectsAllowed(0.0, 0, 0, 10, 0), 1);        // first one at t = 0
  EXPECT_EQ(ConnectsAllowed(0.55, 1, 0, 10, 0), 5);       // #1..#5 due by 0.5 s
  EXPECT_EQ(ConnectsAllowed(0.55, 6, 0, 10, 0), 0);
  EXPECT_EQ(ConnectsAllowed(10.0, 0, 30, 0, 32), 2);      // concurrency cap
  EXPECT_EQ(ConnectsAllowed(10.0, 0, 40, 0, 32), 0);
}

TEST(OnvifClock, FormatsUtc) {
  EXPECT_EQ(FormatOnvifClock(1795593600123ull), "20261125T080000.123Z");
}

// ---------------------------------------------------------------- CSV / builder

TEST(RtspCsv, HeaderAndEscaping) {
  RtspSessionStats s;
  s.id = 7;
  s.label = "a,b";
  s.error = "say \"hi\"";
  s.state = SessionState::Playing;
  std::ostringstream out;
  WriteStatsCsv(out, {s});
  const std::string csv = out.str();
  EXPECT_EQ(csv.rfind("id,label,url,state,", 0), 0u);
  EXPECT_NE(csv.find("7,\"a,b\",,Playing,\"say \"\"hi\"\"\""), std::string::npos) << csv;
}

TEST(RtspBuilder, TransportAndPlaybackApplied) {
  RtspSettings s;
  s.session_count = 2;
  s.transport = 0;
  s.playback = true;
  s.playback_start = "1795593600000";
  s.playback_end = "2026-11-25 09:00:00Z";
  s.playback_scale = "2";
  ASSERT_EQ(ValidateRtspSettings(s), "");
  auto v = BuildTemplateSessions(s, "");
  ASSERT_EQ(v.size(), 2u);
  EXPECT_EQ(v[1].transport, RtspTransport::Udp);
  EXPECT_TRUE(v[1].playback.enabled);
  EXPECT_EQ(v[1].playback.start_ms, 1795593600000ull);
  EXPECT_EQ(v[1].playback.end_ms, 1795597200000ull);
  EXPECT_FLOAT_EQ(v[1].playback.scale, 2.0f);
}

TEST(RtspBuilder, ValidatesPlaybackRange) {
  RtspSettings s;
  s.playback = true;
  EXPECT_NE(ValidateRtspSettings(s), "");  // no start
  s.playback_start = "1795593600000";
  s.playback_end = "1795593500000";
  EXPECT_NE(ValidateRtspSettings(s), "");  // end before start
  s.playback_end.clear();
  EXPECT_EQ(ValidateRtspSettings(s), "");
  s.playback = false;
  s.playback_start = "garbage";
  EXPECT_EQ(ValidateRtspSettings(s), "");  // live ignores playback fields
}

TEST(RtspBuilder, LoadOptions) {
  RtspSettings s;
  s.connects_per_sec = 5;
  s.max_concurrent_connects = 8;
  s.reconnect = true;
  s.reconnect_delay_ms = 1500;
  auto o = LoadOptionsFrom(s);
  EXPECT_EQ(o.connects_per_sec, 5);
  EXPECT_EQ(o.max_concurrent_connects, 8);
  EXPECT_TRUE(o.reconnect);
  EXPECT_EQ(o.reconnect_delay_ms, 1500);
}
