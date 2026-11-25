#pragma once
// Minimal planar/semi-planar YUV 4:2:0 -> BGRA conversion (BT.601 limited or full range).
// Kept independent of FFmpeg so it can be unit-tested and so we do not depend on swscale.

#include <cstdint>
#include <vector>

namespace tester {

enum class YuvLayout { I420, NV12 };

struct YuvPlanes {
  YuvLayout layout = YuvLayout::I420;
  int width = 0;
  int height = 0;
  const uint8_t* y = nullptr;
  const uint8_t* u = nullptr;  // NV12: interleaved UV plane
  const uint8_t* v = nullptr;  // unused for NV12
  int y_stride = 0;
  int u_stride = 0;
  int v_stride = 0;
  bool full_range = false;  // JPEG range (yuvj420p)
};

// Writes width*height*4 bytes (B,G,R,A) into `out`. Returns false on invalid input.
bool ConvertToBgra(const YuvPlanes& in, std::vector<uint8_t>& out);

}  // namespace tester
