#pragma once
// Streaming decoder for playback: one persistent FFmpeg context, packets fed in order, every
// decoded picture returned as a compact CPU YUV frame (NV12, or P010 for 10-bit) that the GPU
// converts at presentation time. Unlike FrameDecoder (peek), nothing is re-decoded per frame.
//
// D3D11VA is used when requested and available; decoded surfaces are copied to CPU memory so
// frames can be queued / buffered for reverse playback without holding decoder surfaces.

#include <d3d11.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Pnx++/Media/MediaDefine.h"
#include "tester/frame_decoder.h"  // DecodeMode

struct AVCodecContext;
struct AVBufferRef;
struct AVFrame;
struct AVPacket;

namespace tester {

struct YuvFrame {
  uint64_t timestamp_ms = 0;
  int width = 0;
  int height = 0;
  bool p010 = false;  // 16-bit samples (10-bit content in the high bits); NV12 otherwise
  bool full_range = false;
  bool bt709 = false;
  int y_pitch = 0;   // bytes per row of `y`
  int uv_pitch = 0;  // bytes per row of `uv` (interleaved U,V; (height+1)/2 rows)
  std::vector<uint8_t> y;
  std::vector<uint8_t> uv;
  bool hardware = false;  // decoded with D3D11VA

  size_t Bytes() const { return y.size() + uv.size(); }
};
using YuvFramePtr = std::shared_ptr<YuvFrame>;

// A D3D11 device with video support on the same adapter as `ui` (or the default adapter), for HW
// decoding off the UI's device: sharing the UI device makes every decoded surface's GPU->CPU copy
// wait for the UI thread's rendering / vsync. The caller releases it. nullptr if it cannot be created.
ID3D11Device* CreateDecodeDevice(ID3D11Device* ui);

class StreamDecoder {
 public:
  StreamDecoder() = default;
  ~StreamDecoder();
  StreamDecoder(const StreamDecoder&) = delete;
  StreamDecoder& operator=(const StreamDecoder&) = delete;

  // Takes effect at the next Begin(). `device` is needed for Hardware.
  void SetMode(DecodeMode mode, ID3D11Device* device);

  // Software decoding only. LowDelay: each picture comes out right after its packet (slice threads;
  // camera streams usually have one slice per picture, so this is close to one core).
  // Throughput: frame threads on all cores, pictures come out a few packets later (Drain() returns
  // the rest). Takes effect at the next Begin().
  enum class Threading { LowDelay, Throughput };
  void SetThreading(Threading t) { threading_ = t; }
  // The open software context uses another threading than requested (reopened at the next Begin()).
  bool ThreadingPending() const { return ctx_ && !hw_active_ && threading_ != opened_threading_; }

  // Prepares for a new run of packets starting at an I-frame: (re)opens the context when the
  // codec or mode changed, otherwise only flushes it.
  bool Begin(Pnx::Media::VideoCodecType codec, std::string& error);
  // Feeds one packet; appends the pictures that became available (usually exactly one).
  bool Push(const uint8_t* data, size_t size, uint64_t timestamp_ms, std::vector<YuvFramePtr>& out, std::string& error);
  // Returns the pictures still held by the decoder (end of a GOP / of the data) and resets it.
  void Drain(std::vector<YuvFramePtr>& out);

  bool IsOpen() const { return ctx_ != nullptr; }

  // High-speed playback: every packet is still decoded (the reference chain needs it), but a picture
  // closer than `ms` (media time) to the previous one returned is not copied out of the decoder.
  // 0 returns every picture. Skipped pictures are counted in Times().not_output.
  void SetOutputInterval(uint64_t ms) { output_interval_ms_ = ms; }

  // Time spent per step since construction (ms), for throughput analysis.
  struct Timing {
    double decode = 0;    // avcodec_send_packet / receive_frame
    double transfer = 0;  // HW: GPU surface -> CPU (av_hwframe_transfer_data)
    double copy = 0;      // into the compact YuvFrame
    uint64_t frames = 0;
    uint64_t not_output = 0;  // decoded, not copied out (SetOutputInterval)
  };
  const Timing& Times() const { return timing_; }
  bool Hardware() const { return hw_active_; }
  Pnx::Media::VideoCodecType Codec() const { return codec_; }
  const std::string& FallbackReason() const { return fallback_reason_; }

 private:
  bool Open(Pnx::Media::VideoCodecType codec, bool hw, std::string& error);
  void Close();
  void Receive(std::vector<YuvFramePtr>& out);
  bool ToYuv(AVFrame* frame, YuvFrame& out);

  DecodeMode mode_ = DecodeMode::Software;
  ID3D11Device* device_ = nullptr;
  AVBufferRef* hw_device_ = nullptr;
  bool hw_active_ = false;
  Pnx::Media::VideoCodecType codec_ = Pnx::Media::VideoCodecType::Unknown;
  DecodeMode opened_mode_ = DecodeMode::Software;
  Threading threading_ = Threading::LowDelay;
  Threading opened_threading_ = Threading::LowDelay;
  AVCodecContext* ctx_ = nullptr;
  AVPacket* packet_ = nullptr;
  AVFrame* frame_ = nullptr;
  AVFrame* sw_frame_ = nullptr;
  std::string fallback_reason_;
  Timing timing_;
  uint64_t output_interval_ms_ = 0;
  bool have_last_output_ = false;
  uint64_t last_output_ms_ = 0;
};

}  // namespace tester
