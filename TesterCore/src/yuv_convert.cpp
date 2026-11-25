#include "tester/yuv_convert.h"

#include <algorithm>

namespace tester {

namespace {

inline uint8_t Clamp8(int v) { return static_cast<uint8_t>(std::clamp(v, 0, 255)); }

}  // namespace

bool ConvertToBgra(const YuvPlanes& in, std::vector<uint8_t>& out) {
  if (in.width <= 0 || in.height <= 0 || !in.y || !in.u || in.y_stride < in.width)
    return false;
  if (in.layout == YuvLayout::I420 && (!in.v || in.u_stride < (in.width + 1) / 2 || in.v_stride < (in.width + 1) / 2))
    return false;
  if (in.layout == YuvLayout::NV12 && in.u_stride < ((in.width + 1) / 2) * 2)
    return false;

  out.resize(static_cast<size_t>(in.width) * in.height * 4);
  // BT.601 integer coefficients (x256).
  const int y_off = in.full_range ? 0 : 16;
  const int y_mul = in.full_range ? 256 : 298;
  const int rv = in.full_range ? 359 : 409;
  const int gu = in.full_range ? 88 : 100;
  const int gv = in.full_range ? 183 : 208;
  const int bu = in.full_range ? 454 : 516;

  for (int row = 0; row < in.height; ++row) {
    const uint8_t* yrow = in.y + static_cast<size_t>(row) * in.y_stride;
    const uint8_t* urow = in.u + static_cast<size_t>(row / 2) * in.u_stride;
    const uint8_t* vrow = in.layout == YuvLayout::I420 ? in.v + static_cast<size_t>(row / 2) * in.v_stride : nullptr;
    uint8_t* dst = out.data() + static_cast<size_t>(row) * in.width * 4;
    for (int col = 0; col < in.width; ++col) {
      int u, v;
      if (in.layout == YuvLayout::I420) {
        u = urow[col / 2];
        v = vrow[col / 2];
      } else {
        u = urow[(col / 2) * 2];
        v = urow[(col / 2) * 2 + 1];
      }
      const int c = y_mul * (yrow[col] - y_off);
      const int d = u - 128;
      const int e = v - 128;
      dst[0] = Clamp8((c + bu * d + 128) >> 8);
      dst[1] = Clamp8((c - gu * d - gv * e + 128) >> 8);
      dst[2] = Clamp8((c + rv * e + 128) >> 8);
      dst[3] = 255;
      dst += 4;
    }
  }
  return true;
}

}  // namespace tester
