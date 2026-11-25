#pragma once
// FFmpeg decoder that reconstructs one target frame from its GOP chain.
//
//   Software mode: CPU decode -> CPU YUV->BGRA            (DecodedImage::bgra)
//   Hardware mode: D3D11VA decode on the caller's D3D11 device; the picture stays on the
//                  GPU (DecodedImage::gpu) and is converted by GpuYuvConverter. If the codec
//                  or GPU cannot do it, the frame is decoded in software and
//                  DecodedImage::fallback_reason says why.

#include <d3d11.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Pnx++/Media/MediaDefine.h"

struct AVCodecContext;
struct AVBufferRef;
struct AVFrame;
struct AVPacket;

namespace tester {

enum class DecodeMode { Software, Hardware };

// A decoded picture that lives in a D3D11 decoder texture (array slice).
struct GpuFrame {
  ID3D11Texture2D* texture = nullptr;  // owned by the decoder pool, valid while keep_alive lives
  unsigned array_index = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;  // NV12 or P010
  int width = 0;
  int height = 0;
  bool full_range = false;
  bool bt709 = false;
  std::shared_ptr<void> keep_alive;  // holds the AVFrame (returns the surface to the pool when released)
};

struct DecodedImage {
  int width = 0;
  int height = 0;
  bool hardware = false;      // true: `gpu` is filled, `bgra` is empty
  std::vector<uint8_t> bgra;  // software result, width * height * 4
  GpuFrame gpu;               // hardware result
  std::string pixel_format;   // decoder output format name
  bool bt709 = false;
  bool full_range = false;
  std::string fallback_reason;  // set when Hardware was requested but Software was used
};

struct PacketView {
  const uint8_t* data = nullptr;
  size_t size = 0;
};

class FrameDecoder {
 public:
  FrameDecoder() = default;
  ~FrameDecoder();
  FrameDecoder(const FrameDecoder&) = delete;
  FrameDecoder& operator=(const FrameDecoder&) = delete;

  // `device` is required for Hardware mode. It must be created with
  // D3D11_CREATE_DEVICE_VIDEO_SUPPORT; multithread protection is enabled on it here.
  void SetMode(DecodeMode mode, ID3D11Device* device);
  DecodeMode Mode() const { return mode_; }

  // Feeds `chain` (GOP start .. target) and returns the picture of the *last* packet.
  // `error` may hold a non-fatal warning when true is returned.
  bool DecodeChain(Pnx::Media::VideoCodecType codec, const std::vector<PacketView>& chain, DecodedImage& out, std::string& error);

  static bool IsSupported(Pnx::Media::VideoCodecType codec);
  static bool HasD3D11VA(Pnx::Media::VideoCodecType codec);

 private:
  bool Open(Pnx::Media::VideoCodecType codec, bool hw, std::string& error);
  void CloseCodec();
  bool EnsureHwDevice(std::string& error);
  bool Decode(Pnx::Media::VideoCodecType codec, bool hw, const std::vector<PacketView>& chain, DecodedImage& out, std::string& error);
  bool ToCpuImage(AVFrame* frame, DecodedImage& out, std::string& error);
  bool ToGpuFrame(AVFrame* frame, DecodedImage& out, std::string& error);

  DecodeMode mode_ = DecodeMode::Software;
  ID3D11Device* device_ = nullptr;  // not owned (FFmpeg holds its own reference)
  AVBufferRef* hw_device_ = nullptr;

  bool ctx_hw_ = false;
  Pnx::Media::VideoCodecType codec_ = Pnx::Media::VideoCodecType::Unknown;
  AVCodecContext* ctx_ = nullptr;
  AVPacket* packet_ = nullptr;
  AVFrame* frame_ = nullptr;
  AVFrame* target_ = nullptr;
  AVFrame* sw_frame_ = nullptr;
};

}  // namespace tester
