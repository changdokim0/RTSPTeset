#pragma once
// FFmpeg decoder that reconstructs one target frame from its GOP chain.
// Tries D3D11VA hardware decoding when enabled and silently falls back to software.

#include <cstdint>
#include <string>
#include <vector>

#include "Pnx++/Media/MediaDefine.h"

struct AVCodecContext;
struct AVBufferRef;
struct AVFrame;
struct AVPacket;

namespace tester {

struct DecodedImage {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> bgra;  // width * height * 4
  std::string pixel_format;   // decoder output format name
  bool hardware = false;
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

  void SetHardwareEnabled(bool enabled) { hw_enabled_ = enabled; }

  // Feeds `chain` (GOP start .. target) and returns the picture of the *last* packet.
  bool DecodeChain(Pnx::Media::VideoCodecType codec, const std::vector<PacketView>& chain, DecodedImage& out, std::string& error);

  static bool IsSupported(Pnx::Media::VideoCodecType codec);

 private:
  bool Open(Pnx::Media::VideoCodecType codec, bool try_hw, std::string& error);
  void Close();
  bool ToImage(AVFrame* frame, DecodedImage& out, std::string& error);

  bool hw_enabled_ = true;
  bool hw_active_ = false;
  bool hw_failed_ = false;  // remember a HW failure and stay on SW afterwards
  Pnx::Media::VideoCodecType codec_ = Pnx::Media::VideoCodecType::Unknown;
  AVCodecContext* ctx_ = nullptr;
  AVBufferRef* hw_device_ = nullptr;
  AVPacket* packet_ = nullptr;
  AVFrame* frame_ = nullptr;
  AVFrame* target_ = nullptr;
  AVFrame* sw_frame_ = nullptr;
};

}  // namespace tester
