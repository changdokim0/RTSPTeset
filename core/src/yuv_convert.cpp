#include "tester/yuv_convert.h"

#include <algorithm>

namespace tester {

namespace {

inline uint8_t Clamp8(int v) { return static_cast<uint8_t>(std::clamp(v, 0, 255)); }

struct IntCoeffs {
  int y_off, y_mul, rv, gu, gv, bu;  // x256
};

IntCoeffs GetIntCoeffs(bool full_range, bool bt709) {
  if (bt709)
    return full_range ? IntCoeffs{0, 256, 403, 48, 120, 475} : IntCoeffs{16, 298, 459, 55, 136, 541};
  return full_range ? IntCoeffs{0, 256, 359, 88, 183, 454} : IntCoeffs{16, 298, 409, 100, 208, 516};
}

}  // namespace

YuvMatrix GetYuvMatrix(bool full_range, bool bt709) {
  // Limited range: Y in [16,235], C in [16,240] (8-bit scale).
  const float ys = full_range ? 1.0f : 255.0f / 219.0f;
  const float cs = full_range ? 1.0f : 255.0f / 224.0f;
  float kr, kg_u, kg_v, kb;
  if (bt709) {
    kr = 1.5748f; kg_u = 0.1873f; kg_v = 0.4681f; kb = 1.8556f;
  } else {
    kr = 1.402f; kg_u = 0.344136f; kg_v = 0.714136f; kb = 1.772f;
  }
  YuvMatrix m{};
  m.rows[0][0] = ys; m.rows[0][1] = 0.0f;         m.rows[0][2] = kr * cs;
  m.rows[1][0] = ys; m.rows[1][1] = -kg_u * cs;   m.rows[1][2] = -kg_v * cs;
  m.rows[2][0] = ys; m.rows[2][1] = kb * cs;      m.rows[2][2] = 0.0f;
  m.offset[0] = full_range ? 0.0f : 16.0f / 255.0f;
  m.offset[1] = 128.0f / 255.0f;
  m.offset[2] = 128.0f / 255.0f;
  return m;
}

bool ConvertToBgra(const YuvPlanes& in, std::vector<uint8_t>& out) {
  if (in.width <= 0 || in.height <= 0 || !in.y || !in.u || in.y_stride < in.width)
    return false;
  if (in.layout == YuvLayout::I420 && (!in.v || in.u_stride < (in.width + 1) / 2 || in.v_stride < (in.width + 1) / 2))
    return false;
  if (in.layout == YuvLayout::NV12 && in.u_stride < ((in.width + 1) / 2) * 2)
    return false;

  out.resize(static_cast<size_t>(in.width) * in.height * 4);
  const IntCoeffs k = GetIntCoeffs(in.full_range, in.bt709);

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
      const int c = k.y_mul * (yrow[col] - k.y_off);
      const int d = u - 128;
      const int e = v - 128;
      dst[0] = Clamp8((c + k.bu * d + 128) >> 8);
      dst[1] = Clamp8((c - k.gu * d - k.gv * e + 128) >> 8);
      dst[2] = Clamp8((c + k.rv * e + 128) >> 8);
      dst[3] = 255;
      dst += 4;
    }
  }
  return true;
}

}  // namespace tester
