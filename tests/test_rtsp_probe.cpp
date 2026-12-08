// RTSP measurement building blocks (tester/rtsp_probe.h), CSV export and session building.
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <sstream>

#include "tester/live_feed.h"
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
  s.channel_count = 2;
  s.transport = 0;
  s.playback = true;
  s.playback_start = "1795593600000";
  s.playback_end = "2026-11-25 09:00:00Z";
  s.playback_scale = "2";
  ASSERT_EQ(ValidateRtspSettings(s), "");
  auto v = BuildSessions(s, "");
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

// ---------------------------------------------------------------- pictures from per-NAL callbacks
//
// The RTSP library calls the frame callback once per NAL unit (H.264 / H.265): an H.265 key picture
// of the BLAZE virtual device arrives as VPS, SPS, PPS, IDR slice - four callbacks, one picture.

namespace {
using Nals = std::vector<std::vector<uint8_t>>;

std::vector<uint8_t> Nal(std::initializer_list<uint8_t> bytes) {
  std::vector<uint8_t> v = {0, 0, 0, 1};
  v.insert(v.end(), bytes);
  return v;
}

// One H.265 picture as the library hands it over. `slice_bytes`: size of each slice NAL unit.
Nals H265Picture(bool key, int slices = 1, size_t slice_bytes = 8) {
  Nals out;
  if (key) {
    out.push_back(Nal({0x40, 0x01, 0x0C}));  // VPS
    out.push_back(Nal({0x42, 0x01, 0x01}));  // SPS
    out.push_back(Nal({0x44, 0x01, 0xC1}));  // PPS
  }
  for (int s = 0; s < slices; ++s) {
    const uint8_t type = key ? 19 : 1;  // IDR_W_RADL / TRAIL_R
    auto n = Nal({static_cast<uint8_t>(type << 1), 0x01, static_cast<uint8_t>(s == 0 ? 0x80 : 0x40)});
    n.resize(std::max(n.size(), slice_bytes), 0xAA);
    out.push_back(n);
  }
  return out;
}

// Feeds pictures the way RtspSession does: PictureSplitter decides Add() or AddToFrame().
struct ProbeFeeder {
  FrameProbe probe;
  PictureSplitter splitter;
  void Feed(double arrival_ms, int64_t media_ms, const Nals& nals) {
    for (const auto& n : nals) {
      const bool key = IsKeyFrame("H265", n.data(), n.size());
      if (splitter.StartsPicture("H265", media_ms, n.data(), n.size()))
        probe.Add(arrival_ms, media_ms, n.size(), key);
      else
        probe.AddToFrame(n.size(), key);
    }
  }
};

// Deterministic noise in [-1, 1].
struct Noise {
  uint32_t state = 12345;
  double Next() {
    state = state * 1664525u + 1013904223u;
    return static_cast<double>(state >> 8) / static_cast<double>(1u << 24) * 2.0 - 1.0;
  }
};
}  // namespace

TEST(PictureSplitter, H265ParameterSetsAndSlicesAreOnePicture) {
  PictureSplitter s;
  const Nals key = H265Picture(true, 2), p = H265Picture(false);
  std::vector<bool> starts;
  for (const auto& n : key)
    starts.push_back(s.StartsPicture("H265", 1000, n.data(), n.size()));
  EXPECT_EQ(starts, (std::vector<bool>{true, false, false, false, false}));
  EXPECT_TRUE(s.StartsPicture("H265", 1067, p[0].data(), p[0].size()));
  // Same timestamp again, but a first slice after a slice: the next picture.
  EXPECT_TRUE(s.StartsPicture("H265", 1067, p[0].data(), p[0].size()));
}

TEST(PictureSplitter, H264FirstMbInSlice) {
  PictureSplitter s;
  const auto sps = Nal({0x67, 0x42}), pps = Nal({0x68, 0xCE});
  const auto idr_first = Nal({0x65, 0x88}), idr_second = Nal({0x65, 0x40});  // first_mb_in_slice 0 / not 0
  const auto p_first = Nal({0x41, 0x9A});
  EXPECT_TRUE(s.StartsPicture("H264", 0, sps.data(), sps.size()));
  EXPECT_FALSE(s.StartsPicture("H264", 0, pps.data(), pps.size()));
  EXPECT_FALSE(s.StartsPicture("H264", 0, idr_first.data(), idr_first.size()));
  EXPECT_FALSE(s.StartsPicture("H264", 0, idr_second.data(), idr_second.size()));
  EXPECT_TRUE(s.StartsPicture("H264", 33, p_first.data(), p_first.size()));
  s.Reset();
  EXPECT_TRUE(s.StartsPicture("H264", 33, p_first.data(), p_first.size()));  // new connection
}

TEST(PictureSplitter, OtherCodecsEveryCallbackIsAPicture) {
  PictureSplitter s;
  const uint8_t jpeg[] = {0xFF, 0xD8};
  EXPECT_TRUE(s.StartsPicture("JPEG", 0, jpeg, sizeof(jpeg)));
  EXPECT_TRUE(s.StartsPicture("JPEG", 0, jpeg, sizeof(jpeg)));
}

TEST(FrameProbe, NalUnitsOfAPictureCountOnce) {
  // 15 fps, a key picture every 30 (VPS/SPS/PPS/IDR = 4 callbacks): the old per-callback count
  // showed 18 / 15 in turn.
  ProbeFeeder f;
  for (int i = 0; i < 15 * 20; ++i)
    f.Feed(i * 1000.0 / 15.0, i * 1000 / 15, H265Picture(i % 30 == 0));
  const auto& s = f.probe.Stats();
  EXPECT_EQ(s.frames, 300u);
  EXPECT_EQ(s.key_frames, 10u);
  EXPECT_EQ(s.gop_frames, 30u);
  EXPECT_NEAR(s.key_interval_ms, 2000.0, 1.0);
  EXPECT_NEAR(s.fps, 15.0, 0.01);
  EXPECT_NEAR(s.rate_window_ms, 4000.0, 1.0);  // two whole GOPs
}

TEST(FrameProbe, RatesDoNotMoveWithArrivalJitter) {
  // 15 fps for 60 s, key picture (10x the size) every 30, media timestamps +-3 ms (camera clock),
  // arrival +-40 ms (network / receive threads). Every value shown after the first windows must read
  // 15.0 fps, and Mbps must not swing with the key pictures.
  ProbeFeeder f;
  Noise noise;
  std::vector<double> fps, mbps;
  for (int i = 0; i < 15 * 60; ++i) {
    const int64_t media = static_cast<int64_t>(std::lround(i * 1000.0 / 15.0 + 3.0 * noise.Next()));
    const double arrival = i * 1000.0 / 15.0 + 40.0 * noise.Next() + 40.0;
    f.Feed(arrival, media, H265Picture(i % 30 == 0, 1, i % 30 == 0 ? 40000 : 4000));
    if (i >= 15 * 6) {
      fps.push_back(f.probe.Stats().fps);
      mbps.push_back(f.probe.Stats().mbps);
    }
  }
  for (double v : fps) {
    char shown[16];
    std::snprintf(shown, sizeof(shown), "%.1f", v);
    ASSERT_STREQ(shown, "15.0") << v;
  }
  const auto [lo, hi] = std::minmax_element(mbps.begin(), mbps.end());
  EXPECT_LT((*hi - *lo) / *lo, 0.005) << *lo << " .. " << *hi;
}

TEST(FrameProbe, PicturesLeftOutLowerFps) {
  // The sender leaves out 3 of every 15 pictures (timestamps keep running): 12 fps.
  ProbeFeeder f;
  for (int i = 0; i < 15 * 30; ++i) {
    if (i % 15 >= 12)
      continue;
    f.Feed(i * 1000.0 / 15.0, i * 1000 / 15, H265Picture(i % 30 == 0));
  }
  EXPECT_NEAR(f.probe.Stats().fps, 12.0, 0.05);
}

TEST(FrameProbe, TimestampWrapStartsTheWindowOver) {
  ProbeFeeder f;
  const int64_t wrap_ms = (int64_t(1) << 32) * 1000 / 90000;  // 90 kHz RTP clock wraps here
  int64_t media = wrap_ms - 10000;
  double arrival = 0;
  for (int i = 0; i < 15 * 30; ++i, arrival += 1000.0 / 15.0) {
    media += 67;
    if (media >= wrap_ms)
      media -= wrap_ms;
    f.Feed(arrival, media, H265Picture(i % 30 == 0));
    if (i > 15 * 6)
      ASSERT_NEAR(f.probe.Stats().fps, 1000.0 / 67.0, 0.05) << "picture " << i;
  }
  EXPECT_EQ(f.probe.Stats().ts_backwards, 1u);
}

TEST(FrameProbe, GopLongerThanTheWindowUsesSlidingRates) {
  ProbeFeeder f;
  for (int i = 0; i < 15 * 20; ++i)
    f.Feed(i * 1000.0 / 15.0, i * 1000 / 15, H265Picture(i % (15 * 12) == 0));  // key every 12 s
  EXPECT_NEAR(f.probe.Stats().fps, 15.0, 0.05);
  EXPECT_LE(f.probe.Stats().rate_window_ms, static_cast<double>(FrameProbe::kMinRateWindowMs));
}

// ---------------------------------------------------------------- RTP payload

TEST(RtpPayload, OffsetSkipsCsrcsAndExtension) {
  std::vector<uint8_t> plain(14, 0);
  plain[0] = 0x80;
  EXPECT_EQ(RtpPayloadOffset(plain.data(), plain.size()), 12u);
  std::vector<uint8_t> csrc(24, 0);
  csrc[0] = 0x82;  // 2 CSRCs
  EXPECT_EQ(RtpPayloadOffset(csrc.data(), csrc.size()), 20u);
  std::vector<uint8_t> ext(32, 0);
  ext[0] = 0x90;  // extension of 3 words (ONVIF replay)
  ext[14] = 0;
  ext[15] = 3;
  EXPECT_EQ(RtpPayloadOffset(ext.data(), ext.size()), 28u);
  EXPECT_FALSE(RtpPayloadOffset(ext.data(), 20));
}

TEST(RtpPayload, AggregationPackets) {
  const uint8_t stap_a[] = {0x18}, fu_a[] = {0x1C}, ap[] = {0x60, 0x01}, fu[] = {0x62, 0x01};
  EXPECT_TRUE(IsAggregationPayload("H264", stap_a, sizeof(stap_a)));
  EXPECT_FALSE(IsAggregationPayload("H264", fu_a, sizeof(fu_a)));
  EXPECT_TRUE(IsAggregationPayload("H265", ap, sizeof(ap)));
  EXPECT_FALSE(IsAggregationPayload("H265", fu, sizeof(fu)));
  EXPECT_FALSE(IsAggregationPayload("JPEG", ap, sizeof(ap)));
}

// ---------------------------------------------------------------- live feed

TEST(LiveFrameAssembler, JoinsThePictureAndPrefixesExtradataToKeyPictures) {
  LiveFrameAssembler a;
  const auto sdp_params = Nal({0x40, 0x01, 0x0C});
  a.Reset(Pnx::Media::VideoCodecType::H265, sdp_params);
  const auto t = std::chrono::steady_clock::now();
  const Nals key = H265Picture(true), p = H265Picture(false);
  size_t key_bytes = sdp_params.size();
  for (size_t i = 0; i < key.size(); ++i) {
    EXPECT_FALSE(a.Add(key[i].data(), key[i].size(), 1000, IsKeyFrame("H265", key[i].data(), key[i].size()), i == 0, t));
    key_bytes += key[i].size();
  }
  auto first = a.End();  // marker bit
  ASSERT_TRUE(first);
  EXPECT_TRUE(first->key);
  EXPECT_EQ(first->media_ms, 1000);
  EXPECT_EQ(first->codec, Pnx::Media::VideoCodecType::H265);
  EXPECT_EQ(first->data.size(), key_bytes);
  EXPECT_EQ(first->data[4], 0x40);
  EXPECT_FALSE(a.End());  // nothing pending
  // Without a marker: the next picture's start completes it.
  EXPECT_FALSE(a.Add(p[0].data(), p[0].size(), 1067, false, true, t));
  auto second = a.Add(p[0].data(), p[0].size(), 1133, false, true, t);
  ASSERT_TRUE(second);
  EXPECT_FALSE(second->key);
  EXPECT_EQ(second->media_ms, 1067);
  EXPECT_EQ(second->data.size(), p[0].size());  // no extradata on non-key pictures
}

TEST(LiveFeed, StartsAtAKeyPictureAndResyncsAfterOverflow) {
  LiveFeed feed;
  auto picture = [](int64_t ms, bool key) {
    LiveFrame f;
    f.media_ms = ms;
    f.key = key;
    f.data = {0, 0, 0, 1, 0x02};
    return f;
  };
  feed.Push(picture(0, false));  // no key picture yet
  feed.Push(picture(67, true));
  feed.Push(picture(133, false));
  EXPECT_EQ(feed.Stats().dropped, 1u);
  auto f = feed.Pop(std::chrono::milliseconds(0));
  ASSERT_TRUE(f);
  EXPECT_EQ(f->media_ms, 67);
  // A decoder that does not keep up: the queue is dropped, and the next key picture starts again.
  for (size_t i = 0; i < LiveFeed::kCapacity + 5; ++i)
    feed.Push(picture(200 + static_cast<int64_t>(i), false));
  EXPECT_FALSE(feed.Pop(std::chrono::milliseconds(0)));
  feed.Push(picture(9000, true));
  f = feed.Pop(std::chrono::milliseconds(0));
  ASSERT_TRUE(f);
  EXPECT_EQ(f->media_ms, 9000);
  feed.Close();
  feed.Push(picture(9067, true));
  EXPECT_FALSE(feed.Pop(std::chrono::milliseconds(1000)));  // returns at once when closed
  EXPECT_TRUE(feed.Closed());
}

TEST(LiveFeed, H265ParameterSetsAndCodecNames) {
  const std::vector<uint8_t> vps = {0, 0, 0, 1, 0x40, 0x01}, idr = {0, 0, 0, 1, 0x26, 0x01};
  EXPECT_TRUE(IsParameterSetsOnly("H265", vps.data(), vps.size()));
  EXPECT_FALSE(IsParameterSetsOnly("H265", idr.data(), idr.size()));
  EXPECT_FALSE(IsParameterSetsOnly("JPEG", vps.data(), vps.size()));
  EXPECT_EQ(VideoCodecFromName("H265"), Pnx::Media::VideoCodecType::H265);
  EXPECT_EQ(VideoCodecFromName("JPEG"), Pnx::Media::VideoCodecType::MJPEG);
}
