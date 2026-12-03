// ArchivePlayer against real data (skipped unless ARCHIVE_TEST_BASE/DRIVES/CHANNEL/TIME are set),
// plus ONVIF metadata parsing unit tests.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <iostream>
#include <thread>

#include "test_helpers.h"
#include "tester/archive_file.h"
#include "tester/archive_player.h"
#include "tester/archive_reader_session.h"
#include "tester/onvif_meta.h"
#include "tester/settings.h"
#include "tester/time_util.h"

using namespace tester;
using testutil::Env;

// ---------------------------------------------------------------- ONVIF metadata

TEST(OnvifMeta, ParsesBoxesWithTransformation) {
  const char* xml =
      "<?xml version=\"1.0\"?><tt:MetadataStream xmlns:tt=\"x\"><tt:VideoAnalytics><tt:Frame UtcTime=\"2026-11-23T00:39:58.500Z\">"
      "<tt:Transformation><tt:Translate x=\"-1.0\" y=\"1.0\"/><tt:Scale x=\"0.003125\" y=\"-0.005556\"/></tt:Transformation>"
      "<tt:Object ObjectId=\"361437\"><tt:Appearance><tt:Shape><tt:BoundingBox left=\"464\" top=\"184\" right=\"480\" bottom=\"212\"/>"
      "</tt:Shape><tt:Class><tt:Type Likelihood=\"0.9\">Human</tt:Type></tt:Class></tt:Appearance></tt:Object>"
      "<tt:Object ObjectId=\"7\"><tt:Appearance><tt:Shape><tt:BoundingBox left=\"0\" top=\"0\" right=\"640\" bottom=\"360\"/>"
      "</tt:Shape></tt:Appearance></tt:Object>"
      "</tt:Frame></tt:VideoAnalytics></tt:MetadataStream>";
  auto boxes = ParseOnvifBoxes(xml);
  ASSERT_EQ(boxes.size(), 2u);
  // 640x360 space: x 464..480 -> 0.725..0.75, y 184..212 -> 0.511..0.589
  EXPECT_NEAR(boxes[0].left, 0.725f, 0.002f);
  EXPECT_NEAR(boxes[0].right, 0.75f, 0.002f);
  EXPECT_NEAR(boxes[0].top, 0.511f, 0.002f);
  EXPECT_NEAR(boxes[0].bottom, 0.589f, 0.002f);
  EXPECT_EQ(boxes[0].object_id, "361437");
  EXPECT_EQ(boxes[0].type, "Human");
  EXPECT_NEAR(boxes[0].likelihood, 0.9f, 1e-6f);
  // full frame
  EXPECT_NEAR(boxes[1].left, 0.0f, 0.002f);
  EXPECT_NEAR(boxes[1].bottom, 1.0f, 0.002f);
  EXPECT_TRUE(boxes[1].type.empty());
}

TEST(OnvifMeta, NoTransformationMeansNormalized) {
  auto boxes = ParseOnvifBoxes("<Object ObjectId=\"1\"><BoundingBox left=\"-1\" top=\"1\" right=\"0\" bottom=\"0\"/></Object>");
  ASSERT_EQ(boxes.size(), 1u);
  EXPECT_NEAR(boxes[0].left, 0.0f, 1e-6f);
  EXPECT_NEAR(boxes[0].right, 0.5f, 1e-6f);
  EXPECT_NEAR(boxes[0].top, 0.0f, 1e-6f);
  EXPECT_NEAR(boxes[0].bottom, 0.5f, 1e-6f);
}

TEST(OnvifMeta, ReportsMotionSource) {
  const char* motion =
      "<tt:MetadataStream><tt:VideoAnalytics><tt:Frame><tt:Extension><bz:MotionSource type=\"ServerSideMD\"/></tt:Extension>"
      "<tt:Transformation><tt:Translate x=\"-1.0\" y=\"1.0\"/><tt:Scale x=\"0.003125\" y=\"-0.005556\"/></tt:Transformation>"
      "<tt:Object ObjectId=\"7\"><tt:Appearance><tt:Shape><tt:BoundingBox left=\"320\" top=\"180\" right=\"640\" bottom=\"360\"/>"
      "</tt:Shape></tt:Appearance></tt:Object></tt:Frame></tt:VideoAnalytics></tt:MetadataStream>";
  std::string source = "x";
  auto boxes = ParseOnvifBoxes(motion, &source);
  EXPECT_EQ(source, "ServerSideMD");
  ASSERT_EQ(boxes.size(), 1u);
  EXPECT_NEAR(boxes[0].left, 0.5f, 0.01f);  // 640x360 space
  EXPECT_NEAR(boxes[0].bottom, 1.0f, 0.01f);
  ParseOnvifBoxes("<tt:MetadataStream><tt:Frame/></tt:MetadataStream>", &source);
  EXPECT_EQ(source, "");  // analytics
}

TEST(OnvifMeta, GarbageDoesNotCrash) {
  EXPECT_TRUE(ParseOnvifBoxes("").empty());
  EXPECT_TRUE(ParseOnvifBoxes("<a><b").empty());
  EXPECT_TRUE(ParseOnvifBoxes("<Object><BoundingBox left=\"x\"").empty());
}

// ---------------------------------------------------------------- player (real data)

namespace {

std::optional<ReaderConfig> PlayerEnv(uint64_t& time_ms) {
  ReaderConfig c;
  c.base_directory = Env("ARCHIVE_TEST_BASE");
  c.drives = SplitList(Env("ARCHIVE_TEST_DRIVES"));
  c.channel_id = Env("ARCHIVE_TEST_CHANNEL");
  std::string p = Env("ARCHIVE_TEST_PROFILE");
  c.profile = p.empty() ? 1 : std::stoi(p);
  auto t = ParseTime(Env("ARCHIVE_TEST_TIME"));
  if (c.base_directory.empty() || c.drives.empty() || c.channel_id.empty() || !t)
    return std::nullopt;
  time_ms = *t;
  return c;
}

// Collects `count` frames from the player queue (or fewer on timeout / end of data).
std::vector<YuvFramePtr> Collect(ArchivePlayer& p, size_t count, int timeout_ms = 20000) {
  std::vector<YuvFramePtr> out;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (out.size() < count && std::chrono::steady_clock::now() < deadline) {
    if (auto f = p.Front()) {
      out.push_back(f->frame);
      p.PopFront();
      continue;
    }
    if (p.State() == PlayState::Ended && !p.Busy())
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return out;
}

bool WaitIdle(ArchivePlayer& p, int timeout_ms = 20000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (!p.Busy() && p.Front())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return false;
}

}  // namespace

TEST(PlayerData, TimelinePeekForwardReverseAndStep) {
  uint64_t t = 0;
  auto cfg = PlayerEnv(t);
  if (!cfg)
    GTEST_SKIP() << "set ARCHIVE_TEST_BASE/DRIVES/CHANNEL/TIME to run this test";

  ArchivePlayer p;
  p.Configure(*cfg, DecodeMode::Software, nullptr);

  // Timeline covers the test time.
  p.RefreshTimeline();
  for (int i = 0; i < 2000 && (!p.Timeline().valid && p.Timeline().message.empty()); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  const TimelineRange tl = p.Timeline();
  ASSERT_TRUE(tl.valid) << tl.message;
  EXPECT_LE(tl.begin_ms, t);
  EXPECT_GE(tl.end_ms, t);
  std::cout << "  timeline: " << tl.message << "\n";

  // Peek: the frame at (or just before) t.
  p.Peek(t);
  ASSERT_TRUE(WaitIdle(p)) << p.Status() << " busy=" << p.Busy() << " next_calls=" << p.Stats().next_calls << " decoded=" << p.Stats().frames_decoded << " skipped=" << p.Stats().skipped_until_key << " fallback=" << p.Stats().fallback;
  auto peek = Collect(p, 1);
  ASSERT_EQ(peek.size(), 1u) << p.Status();
  const uint64_t shown = peek[0]->timestamp_ms;
  EXPECT_LE(shown, t + 1000);
  EXPECT_GT(peek[0]->width, 0);

  // Forward: strictly increasing, starts after the shown frame.
  p.Play(true, shown);
  auto fwd = Collect(p, 60);
  ASSERT_EQ(fwd.size(), 60u) << p.Status();
  EXPECT_GT(fwd.front()->timestamp_ms, shown);
  for (size_t i = 1; i < fwd.size(); ++i)
    ASSERT_GT(fwd[i]->timestamp_ms, fwd[i - 1]->timestamp_ms) << "forward frame " << i;
  const uint64_t fwd_last = fwd.back()->timestamp_ms;
  p.Pause(fwd_last);

  // Reverse from the last forward frame: strictly decreasing, reproduces the forward frames
  // (same timestamps) and continues past the start into earlier GOPs.
  p.Play(false, fwd_last);
  auto rev = Collect(p, 200);
  ASSERT_GE(rev.size(), 150u) << p.Status() << " prev_calls=" << p.Stats().prev_calls << " decoded=" << p.Stats().frames_decoded << " rev_buf=" << p.Stats().reverse_buffered << " first=" << (rev.empty() ? 0 : (int64_t)(rev.front()->timestamp_ms - fwd_last)) << " last=" << (rev.empty() ? 0 : (int64_t)(rev.back()->timestamp_ms - fwd_last));
  EXPECT_LT(rev.front()->timestamp_ms, fwd_last);
  for (size_t i = 1; i < rev.size(); ++i) {
    ASSERT_LT(rev[i]->timestamp_ms, rev[i - 1]->timestamp_ms) << "reverse frame " << i;
    EXPECT_LT(rev[i - 1]->timestamp_ms - rev[i]->timestamp_ms, 1000u) << "reverse jumped at frame " << i;
  }
  // Every forward frame before fwd_last appears in the reverse sequence.
  std::vector<uint64_t> rev_ts;
  for (auto& f : rev)
    rev_ts.push_back(f->timestamp_ms);
  for (size_t i = 0; i + 1 < fwd.size(); ++i)
    EXPECT_NE(std::find(rev_ts.begin(), rev_ts.end(), fwd[i]->timestamp_ms), rev_ts.end()) << "missing in reverse: " << fwd[i]->timestamp_ms;
  const uint64_t rev_last = rev.back()->timestamp_ms;
  p.Pause(rev_last);

  // Step forward / back around the current frame.
  p.Step(true, rev_last);
  ASSERT_TRUE(WaitIdle(p)) << p.Status() << " busy=" << p.Busy() << " next_calls=" << p.Stats().next_calls << " decoded=" << p.Stats().frames_decoded << " skipped=" << p.Stats().skipped_until_key << " fallback=" << p.Stats().fallback;
  auto s1 = Collect(p, 1);
  ASSERT_EQ(s1.size(), 1u);
  EXPECT_GT(s1[0]->timestamp_ms, rev_last);
  p.Step(false, s1[0]->timestamp_ms);
  ASSERT_TRUE(WaitIdle(p)) << p.Status() << " busy=" << p.Busy() << " next_calls=" << p.Stats().next_calls << " decoded=" << p.Stats().frames_decoded << " skipped=" << p.Stats().skipped_until_key << " fallback=" << p.Stats().fallback;
  auto s2 = Collect(p, 1);
  ASSERT_EQ(s2.size(), 1u);
  EXPECT_EQ(s2[0]->timestamp_ms, rev_last);

  const PlayerStats st = p.Stats();
  EXPECT_EQ(st.ts_regressions, 0u);
  std::cout << "  next calls " << st.next_calls << " (avg " << st.avg_next_ms << " ms), prev calls " << st.prev_calls << " (fallbacks " << st.prev_fallbacks << ", avg "
            << st.avg_prev_ms << " ms), decoded " << st.frames_decoded << " (avg " << st.avg_decode_ms << " ms), skipped until key "
            << st.skipped_until_key << "\n";
}

TEST(PlayerData, StreamDecoderKeepsTimestamps) {
  const std::string path = Env("ARCHIVE_TEST_FILE");
  if (path.empty())
    GTEST_SKIP() << "set ARCHIVE_TEST_FILE";
  ArchiveFile file;
  ASSERT_TRUE(file.Load(path, 1, 0).ok);
  StreamDecoder dec;
  dec.SetMode(DecodeMode::Software, nullptr);
  std::vector<YuvFramePtr> out;
  std::vector<uint64_t> in_ts;
  bool started = false;
  std::string err;
  for (const auto& r : file.Records()) {
    if (!r.IsVideo())
      continue;
    if (!started) {
      if (!r.IsKeyFrame())
        continue;
      ASSERT_TRUE(dec.Begin(r.codec, err)) << err;
      started = true;
    }
    in_ts.push_back(r.timestamp_ms);
    dec.Push(PayloadData(r), PayloadSize(r), r.timestamp_ms, out, err);
    if (in_ts.size() == 30)
      break;
  }
  const size_t before_drain = out.size();
  dec.Drain(out);
  std::cout << "  pushed " << in_ts.size() << ", out before drain " << before_drain << ", after " << out.size() << "\n";
  ASSERT_EQ(out.size(), in_ts.size());
  for (size_t i = 0; i < out.size(); ++i)
    EXPECT_EQ(out[i]->timestamp_ms, in_ts[i]) << "frame " << i;
  EXPECT_GE(before_drain, in_ts.size() - 1) << "decoder holds frames back (latency)";
}

TEST(PlayerData, HardwarePeekAndForward) {
  uint64_t t = 0;
  auto cfg = PlayerEnv(t);
  if (!cfg)
    GTEST_SKIP() << "set ARCHIVE_TEST_BASE/DRIVES/CHANNEL/TIME to run this test";
  ID3D11Device* device = nullptr;
  ID3D11DeviceContext* context = nullptr;
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device,
                               nullptr, &context)))
    GTEST_SKIP() << "no hardware D3D11 device with video support";
  {
    ArchivePlayer p;
    p.Configure(*cfg, DecodeMode::Hardware, device);
    p.Peek(t);
    ASSERT_TRUE(WaitIdle(p)) << p.Status();
    auto peek = Collect(p, 1);
    ASSERT_EQ(peek.size(), 1u);
    const PlayerStats st0 = p.Stats();
    if (!st0.fallback.empty())
      GTEST_SKIP() << "D3D11VA not available: " << st0.fallback;
    EXPECT_TRUE(peek[0]->hardware);
    p.Play(true, peek[0]->timestamp_ms);
    auto fwd = Collect(p, 60);
    ASSERT_EQ(fwd.size(), 60u) << p.Status();
    for (size_t i = 1; i < fwd.size(); ++i)
      ASSERT_GT(fwd[i]->timestamp_ms, fwd[i - 1]->timestamp_ms);
    std::cout << "  HW decode avg " << p.Stats().avg_decode_ms << " ms/frame, " << fwd[0]->width << "x" << fwd[0]->height
              << (fwd[0]->p010 ? " P010" : " NV12") << "\n";
  }
  context->Release();
  device->Release();
}

// Timeline click latency, split by step. Prints only (no thresholds): used to tune Peek.
TEST(PlayerData, PeekLatency) {
  uint64_t t = 0;
  auto cfg = PlayerEnv(t);
  if (!cfg)
    GTEST_SKIP() << "set ARCHIVE_TEST_BASE/DRIVES/CHANNEL/TIME to run this test";
  ID3D11Device* device = nullptr;
  ID3D11DeviceContext* context = nullptr;
  D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr,
                    &context);
  for (bool hw : {false, true}) {
    if (hw && !device)
      continue;
    ArchivePlayer p;
    p.Configure(*cfg, hw ? DecodeMode::Hardware : DecodeMode::Software, device);
    for (int64_t offset : {0LL, 37'000LL, 611'000LL, -1'234'000LL, 5'432'100LL}) {
      const auto t0 = std::chrono::steady_clock::now();
      p.Peek(static_cast<uint64_t>(static_cast<int64_t>(t) + offset));
      ASSERT_TRUE(WaitIdle(p)) << p.Status();
      const double wall = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      Collect(p, 1);
      const auto s = p.Stats().last_seek;
      std::printf("  %s peek %+8lld s: total %6.1f ms (wall %6.1f) | seek+gop %6.1f | decode %6.1f (%2d frames) | seek next %6.1f | read next %6.1f\n",
                  hw ? "HW" : "SW", static_cast<long long>(offset / 1000), s.total, wall, s.seek_gop, s.decode, s.decoded, s.seek_next, s.read_next);
    }
  }
  if (context)
    context->Release();
  if (device)
    device->Release();
}

// Timeline scrubbing: each Scrub shows the I-frame of the GOP at that time, quickly.
TEST(PlayerData, ScrubShowsKeyFramesQuickly) {
  uint64_t t = 0;
  auto cfg = PlayerEnv(t);
  if (!cfg)
    GTEST_SKIP() << "set ARCHIVE_TEST_BASE/DRIVES/CHANNEL/TIME to run this test";
  ID3D11Device* device = nullptr;
  ID3D11DeviceContext* context = nullptr;
  D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr,
                    &context);
  for (bool hw : {false, true}) {
    if (hw && !device)
      continue;
    ArchivePlayer p;
    p.Configure(*cfg, hw ? DecodeMode::Hardware : DecodeMode::Software, device);
    int shown = 0;
    double sum = 0, worst = 0;
    constexpr int kSteps = 20;
    const uint64_t step = Env("SCRUB_STEP_S").empty() ? 7'000 : std::stoull(Env("SCRUB_STEP_S")) * 1000;
    for (int i = 0; i < kSteps; ++i) {
      const uint64_t at = t + static_cast<uint64_t>(i) * step;  // default: a drag over ~2 minutes
      const auto t0 = std::chrono::steady_clock::now();
      p.Scrub(at);
      ASSERT_TRUE(WaitIdle(p)) << p.Status();
      auto frames = Collect(p, 1, 2000);
      const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      sum += ms;
      worst = std::max(worst, ms);
      if (!Env("SCRUB_VERBOSE").empty()) {
        const auto s = p.Stats().last_seek;
        std::printf("    %s scrub %2d: %6.1f ms (seek+gop %6.1f, decode %5.1f)\n", hw ? "HW" : "SW", i, ms, s.seek_gop, s.decode);
      }
      if (!frames.empty()) {
        ++shown;
        EXPECT_LE(frames[0]->timestamp_ms, at + 1000) << "scrub " << i;
      } else {
        std::printf("    scrub %d: no frame (%s)\n", i, p.Status().c_str());
      }
    }
    std::printf("  %s scrub: %d/%d shown, avg %.1f ms, worst %.1f ms\n", hw ? "HW" : "SW", shown, kSteps, sum / kSteps, worst);
    EXPECT_GE(shown, kSteps - 2);
  }
  if (context)
    context->Release();
  if (device)
    device->Release();
}

// Reverse playback must continue past a recording gap (GetPrevData across the gap, or the
// Seek + GetStreamGop fallback), like forward playback does.
// ARCHIVE_TEST_GAP_AFTER: a time a few seconds after the end of a recording gap.
TEST(PlayerData, ReverseCrossesRecordingGap) {
  uint64_t t = 0;
  auto cfg = PlayerEnv(t);
  auto after = ParseTime(Env("ARCHIVE_TEST_GAP_AFTER"));
  if (!cfg || !after)
    GTEST_SKIP() << "set ARCHIVE_TEST_BASE/DRIVES/CHANNEL/TIME and ARCHIVE_TEST_GAP_AFTER to run this test";
  for (bool hw : {false}) {
    ArchivePlayer p;
    p.Configure(*cfg, hw ? DecodeMode::Hardware : DecodeMode::Software, nullptr);
    p.Peek(*after);
    ASSERT_TRUE(WaitIdle(p)) << p.Status();
    auto first = Collect(p, 1);
    ASSERT_FALSE(first.empty()) << p.Status();
    p.Play(false, first[0]->timestamp_ms);
    uint64_t prev = first[0]->timestamp_ms, jump_from = 0, jump_to = 0;
    size_t frames = 0, after_jump = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (after_jump < 30 && std::chrono::steady_clock::now() < deadline) {
      if (auto f = p.Front()) {
        const uint64_t ts = f->frame->timestamp_ms;
        p.PopFront();
        ++frames;
        if (!jump_to && prev > ts && prev - ts > 5000) {
          jump_from = prev;
          jump_to = ts;
        } else if (jump_to) {
          EXPECT_LT(ts, prev) << "not descending after the gap";
          ++after_jump;
        }
        prev = ts;
        continue;
      }
      if (p.State() == PlayState::Ended && !p.Busy())
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::printf("  reverse from %s: %zu frames, gap %s -> %s, %zu frames after it, state %d, status '%s', GetPrevData fallbacks %llu\n",
                FormatLocal(first[0]->timestamp_ms).c_str(), frames, jump_from ? FormatLocal(jump_from).c_str() : "-",
                jump_to ? FormatLocal(jump_to).c_str() : "-", after_jump, static_cast<int>(p.State()), p.Status().c_str(),
                static_cast<unsigned long long>(p.Stats().prev_fallbacks));
    EXPECT_GT(jump_to, 0u) << "reverse playback did not cross the gap (last frame " << FormatLocal(prev) << ")";
    EXPECT_GE(after_jump, 30u);
  }
}

// Forward playback throughput without UI pacing: how fast can the player deliver frames, and
// where does the time go? (16x of a 30 fps stream needs ~480 frames/s.)
TEST(PlayerData, ForwardThroughput) {
  uint64_t t = 0;
  auto cfg = PlayerEnv(t);
  if (!cfg)
    GTEST_SKIP() << "set ARCHIVE_TEST_BASE/DRIVES/CHANNEL/TIME to run this test";
  ID3D11Device* device = nullptr;
  ID3D11DeviceContext* context = nullptr;
  D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr,
                    &context);
  struct Run {
    bool hw;
    double speed;
  };
  for (const Run run : {Run{true, 1.0}, Run{true, 16.0}, Run{false, 16.0}}) {
    const bool hw = run.hw;
    if (hw && !device)
      continue;
    ArchivePlayer p;
    p.Configure(*cfg, hw ? DecodeMode::Hardware : DecodeMode::Software, device);
    p.Peek(t);
    ASSERT_TRUE(WaitIdle(p)) << p.Status();
    auto first = Collect(p, 1);
    ASSERT_FALSE(first.empty()) << p.Status();
    const PlayerStats before = p.Stats();
    p.SetSpeed(run.speed);  // > 2x: pictures the UI would skip are not copied out
    p.Play(true, first[0]->timestamp_ms);
    const auto t0 = std::chrono::steady_clock::now();
    uint64_t frames = 0, first_ts = 0, last_ts = 0;
    while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5)) {
      if (auto f = p.Front()) {
        if (!first_ts)
          first_ts = f->frame->timestamp_ms;
        last_ts = f->frame->timestamp_ms;
        ++frames;
        p.PopFront();
      } else if (p.State() == PlayState::Ended) {
        break;
      } else {
        std::this_thread::yield();
      }
    }
    const double wall_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    p.Pause(last_ts);
    WaitIdle(p, 5000);
    const PlayerStats s = p.Stats();
    const uint64_t calls = s.next_calls - before.next_calls;
    std::printf("  %s speed %4.1f: %llu frames out (%llu decoded, not copied) in %.0f ms = %.0f fps, media %.1fx | GetNextData %llu calls avg %.2f ms (%.2f frames/call) | "
                "decode %.2f ms/frame = codec %.2f + transfer %.2f + copy %.2f | meta %llu packets, parse %.2f ms each\n",
                hw ? "HW" : "SW", run.speed, static_cast<unsigned long long>(frames),
                static_cast<unsigned long long>(s.frames_not_output - before.frames_not_output), wall_ms, frames * 1000.0 / wall_ms,
                last_ts > first_ts ? (last_ts - first_ts) / wall_ms : 0.0, static_cast<unsigned long long>(calls), s.avg_next_ms,
                calls ? static_cast<double>(frames) / static_cast<double>(calls) : 0.0, s.avg_decode_ms, s.avg_codec_ms, s.avg_transfer_ms,
                s.avg_copy_ms, static_cast<unsigned long long>(s.meta_packets - before.meta_packets), s.avg_meta_parse_ms);
  }
  if (context)
    context->Release();
  if (device)
    device->Release();
}

// Software decoding speed: slice threads (low delay, what peek / step need) vs frame threads.
TEST(PlayerData, SoftwareDecodeThreading) {
  const std::string path = Env("ARCHIVE_TEST_FILE");
  if (path.empty())
    GTEST_SKIP() << "set ARCHIVE_TEST_FILE";
  ArchiveFile file;
  ASSERT_TRUE(file.Load(path, 1, 0).ok);
  for (auto threading : {StreamDecoder::Threading::LowDelay, StreamDecoder::Threading::Throughput}) {
    StreamDecoder dec;
    dec.SetMode(DecodeMode::Software, nullptr);
    dec.SetThreading(threading);
    std::vector<YuvFramePtr> out;
    std::string err;
    bool started = false;
    size_t pushed = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (const auto& r : file.Records()) {
      if (!r.IsVideo())
        continue;
      if (!started) {
        if (!r.IsKeyFrame())
          continue;
        ASSERT_TRUE(dec.Begin(r.codec, err)) << err;
        started = true;
      }
      dec.Push(PayloadData(r), PayloadSize(r), r.timestamp_ms, out, err);
      out.clear();  // keep memory flat; only the count matters
      if (++pushed == 600)
        break;
    }
    dec.Drain(out);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  SW %s: %zu frames in %.0f ms = %.0f fps (%.2f ms/frame)\n",
                threading == StreamDecoder::Threading::LowDelay ? "low delay (slice threads)" : "throughput (frame threads)", pushed, ms,
                pushed * 1000.0 / ms, ms / pushed);
    EXPECT_EQ(dec.Times().frames, pushed);
  }
}

// archive_manager: Seek(Next) at the last frame before a recording gap, then GetNextData, returns
// that frame forever. Forward playback from inside a gap (peek shows the last frame before it) must
// still reach the next recording. ARCHIVE_TEST_GAP_TIME: a time inside a recording gap.
TEST(PlayerData, ForwardCrossesRecordingGap) {
  uint64_t t = 0;
  auto cfg = PlayerEnv(t);
  auto in_gap = ParseTime(Env("ARCHIVE_TEST_GAP_TIME"));
  if (!cfg || !in_gap)
    GTEST_SKIP() << "set ARCHIVE_TEST_BASE/DRIVES/CHANNEL/TIME and ARCHIVE_TEST_GAP_TIME to run this test";
  for (bool play : {false, true}) {  // step: SW low delay / play: SW frame threads
    ArchivePlayer p;
    p.Configure(*cfg, DecodeMode::Software, nullptr);
    p.Peek(*in_gap);
    ASSERT_TRUE(WaitIdle(p)) << p.Status();
    auto first = Collect(p, 1);
    ASSERT_FALSE(first.empty()) << p.Status();
    const uint64_t before_gap = first[0]->timestamp_ms;
    std::vector<YuvFramePtr> fwd;
    if (play) {
      p.Play(true, before_gap);
      fwd = Collect(p, 10, 20000);
    } else {
      p.Step(true, before_gap);
      ASSERT_TRUE(WaitIdle(p)) << p.Status();
      fwd = Collect(p, 1);
    }
    ASSERT_FALSE(fwd.empty()) << (play ? "play" : "step") << ": " << p.Status();
    std::printf("  %s from %s -> %s (GetNextData repeats sought past: %llu)\n", play ? "play" : "step", FormatLocal(before_gap).c_str(),
                FormatLocal(fwd[0]->timestamp_ms).c_str(), static_cast<unsigned long long>(p.Stats().next_repeats));
    EXPECT_GT(fwd[0]->timestamp_ms, *in_gap) << "did not reach the recording after the gap";
    for (size_t i = 1; i < fwd.size(); ++i)
      EXPECT_GT(fwd[i]->timestamp_ms, fwd[i - 1]->timestamp_ms);
  }
}
