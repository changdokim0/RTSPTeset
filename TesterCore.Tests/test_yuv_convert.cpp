#include <gtest/gtest.h>

#include <algorithm>

#include "tester/yuv_convert.h"

using namespace tester;

namespace {
YuvPlanes I420(const uint8_t* y, const uint8_t* u, const uint8_t* v, int w, int h) {
  YuvPlanes p;
  p.layout = YuvLayout::I420;
  p.width = w;
  p.height = h;
  p.y = y;
  p.u = u;
  p.v = v;
  p.y_stride = w;
  p.u_stride = p.v_stride = (w + 1) / 2;
  return p;
}
}  // namespace

TEST(YuvConvert, LimitedRangeBlackAndWhite) {
  const uint8_t y[4] = {16, 235, 16, 235};
  const uint8_t u[1] = {128}, v[1] = {128};
  std::vector<uint8_t> out;
  ASSERT_TRUE(ConvertToBgra(I420(y, u, v, 2, 2), out));
  ASSERT_EQ(out.size(), 16u);
  EXPECT_EQ(out[0], 0);    // black B
  EXPECT_EQ(out[2], 0);    // black R
  EXPECT_EQ(out[4], 255);  // white B
  EXPECT_EQ(out[6], 255);  // white R
  EXPECT_EQ(out[3], 255);  // alpha
}

TEST(YuvConvert, FullRange) {
  const uint8_t y[4] = {0, 255, 0, 255};
  const uint8_t u[1] = {128}, v[1] = {128};
  auto p = I420(y, u, v, 2, 2);
  p.full_range = true;
  std::vector<uint8_t> out;
  ASSERT_TRUE(ConvertToBgra(p, out));
  EXPECT_EQ(out[0], 0);
  EXPECT_EQ(out[4], 255);
}

TEST(YuvConvert, RedChroma) {
  // BT.601 limited-range red: Y=81 U=90 V=240
  const uint8_t y[4] = {81, 81, 81, 81};
  const uint8_t u[1] = {90}, v[1] = {240};
  std::vector<uint8_t> out;
  ASSERT_TRUE(ConvertToBgra(I420(y, u, v, 2, 2), out));
  EXPECT_LE(out[0], 5);    // B
  EXPECT_LE(out[1], 5);    // G
  EXPECT_GE(out[2], 250);  // R
}

TEST(YuvConvert, Nv12MatchesI420AndHonoursStride) {
  // 4x2 image, Y stride padded to 8, UV stride padded to 6.
  const uint8_t y[16] = {16, 60, 120, 235, 0, 0, 0, 0, 30, 90, 150, 200, 0, 0, 0, 0};
  const uint8_t u[2] = {100, 160}, v[2] = {150, 90};
  const uint8_t uv[6] = {100, 150, 160, 90, 0, 0};
  YuvPlanes a = I420(y, u, v, 4, 2);
  a.y_stride = 8;
  YuvPlanes b = a;
  b.layout = YuvLayout::NV12;
  b.u = uv;
  b.v = nullptr;
  b.u_stride = 6;
  std::vector<uint8_t> oa, ob;
  ASSERT_TRUE(ConvertToBgra(a, oa));
  ASSERT_TRUE(ConvertToBgra(b, ob));
  EXPECT_EQ(oa, ob);
}

TEST(YuvConvert, RejectsInvalidInput) {
  const uint8_t y[4] = {}, u[1] = {}, v[1] = {};
  std::vector<uint8_t> out;
  auto p = I420(y, u, v, 2, 2);
  p.y_stride = 1;
  EXPECT_FALSE(ConvertToBgra(p, out));
  p = I420(y, u, nullptr, 2, 2);
  EXPECT_FALSE(ConvertToBgra(p, out));
  p = I420(y, u, v, 0, 2);
  EXPECT_FALSE(ConvertToBgra(p, out));
}

TEST(YuvConvert, Bt709RedIsPureRed) {
  // BT.709 limited-range red: Y=63 U=102 V=240 (BT.601 would give a darker red).
  const uint8_t y[4] = {63, 63, 63, 63};
  const uint8_t u[1] = {102}, v[1] = {240};
  std::vector<uint8_t> out709, out601;
  auto p = I420(y, u, v, 2, 2);
  p.bt709 = true;
  ASSERT_TRUE(ConvertToBgra(p, out709));
  p.bt709 = false;
  ASSERT_TRUE(ConvertToBgra(p, out601));
  EXPECT_GE(out709[2], 250);
  EXPECT_LE(out709[1], 5);
  EXPECT_LE(out709[0], 5);
  EXPECT_LE(out601[2], 240);
}

// The float matrix (used by the GPU shader) must agree with the integer CPU path.
TEST(YuvConvert, FloatMatrixMatchesIntegerPath) {
  const uint8_t samples[][3] = {{16, 128, 128}, {235, 128, 128}, {81, 90, 240}, {63, 102, 240}, {145, 54, 34}, {41, 240, 110}, {200, 30, 200}};
  for (bool full : {false, true}) {
    for (bool bt709 : {false, true}) {
      const YuvMatrix m = GetYuvMatrix(full, bt709);
      for (const auto& s : samples) {
        const uint8_t y[4] = {s[0], s[0], s[0], s[0]};
        const uint8_t u[1] = {s[1]}, v[1] = {s[2]};
        auto p = I420(y, u, v, 2, 2);
        p.full_range = full;
        p.bt709 = bt709;
        std::vector<uint8_t> out;
        ASSERT_TRUE(ConvertToBgra(p, out));
        const float yuv[3] = {s[0] / 255.0f - m.offset[0], s[1] / 255.0f - m.offset[1], s[2] / 255.0f - m.offset[2]};
        for (int c = 0; c < 3; ++c) {  // c: 0=R 1=G 2=B
          float f = m.rows[c][0] * yuv[0] + m.rows[c][1] * yuv[1] + m.rows[c][2] * yuv[2];
          int expected = static_cast<int>(std::clamp(f, 0.0f, 1.0f) * 255.0f + 0.5f);
          int actual = out[2 - c];  // BGRA
          EXPECT_NEAR(actual, expected, 2) << "full=" << full << " bt709=" << bt709 << " yuv=" << int(s[0]) << "," << int(s[1]) << ","
                                           << int(s[2]) << " channel=" << c;
        }
      }
    }
  }
}
