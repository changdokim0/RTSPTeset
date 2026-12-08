#include "tester/stream_decoder.h"

#include <chrono>
#include <cstring>

#include <dxgi.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
}

#include "ffmpeg_common.h"

namespace tester {

using ffmpeg::AvError;

namespace {
using Clock = std::chrono::steady_clock;
double MsSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
}  // namespace

ID3D11Device* CreateDecodeDevice(ID3D11Device* ui) {
  IDXGIAdapter* adapter = nullptr;
  if (ui) {
    IDXGIDevice* dxgi = nullptr;
    if (SUCCEEDED(ui->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgi))) && dxgi) {
      dxgi->GetAdapter(&adapter);
      dxgi->Release();
    }
  }
  ID3D11Device* device = nullptr;
  HRESULT hr = D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                 D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);
  if (adapter)
    adapter->Release();
  return SUCCEEDED(hr) ? device : nullptr;
}

StreamDecoder::~StreamDecoder() {
  Close();
  av_buffer_unref(&hw_device_);
}

void StreamDecoder::SetMode(DecodeMode mode, ID3D11Device* device) {
  if (device != device_) {
    Close();
    av_buffer_unref(&hw_device_);
    device_ = device;
  }
  mode_ = mode;
}

void StreamDecoder::Close() {
  av_frame_free(&sw_frame_);
  av_frame_free(&frame_);
  av_packet_free(&packet_);
  avcodec_free_context(&ctx_);
  hw_active_ = false;
  codec_ = Pnx::Media::VideoCodecType::Unknown;
}

bool StreamDecoder::Open(Pnx::Media::VideoCodecType codec, bool hw, std::string& error) {
  Close();
  const AVCodec* dec = avcodec_find_decoder(ffmpeg::ToCodecId(codec));
  if (!dec) {
    error = "no FFmpeg decoder for codec " + std::to_string(static_cast<int>(codec));
    return false;
  }
  if (hw) {
    if (!ffmpeg::HasD3D11VA(codec)) {
      error = std::string("no D3D11VA decoder for ") + dec->name;
      return false;
    }
    if (!hw_device_ && !ffmpeg::CreateD3D11VADevice(device_, &hw_device_, error))
      return false;
  }
  ctx_ = avcodec_alloc_context3(dec);
  packet_ = av_packet_alloc();
  frame_ = av_frame_alloc();
  sw_frame_ = av_frame_alloc();
  if (!ctx_ || !packet_ || !frame_ || !sw_frame_) {
    error = "out of memory";
    Close();
    return false;
  }
  if (hw) {
    // Surveillance streams are I/P only: output each picture as soon as it is decoded so peek and
    // frame stepping see exactly the frame that was just read.
    ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
    ctx_->hw_device_ctx = av_buffer_ref(hw_device_);
    ctx_->get_format = ffmpeg::GetD3D11Format;
  } else if (threading_ == Threading::Throughput) {
    // Frame threads decode several pictures in parallel (FFmpeg disables them with LOW_DELAY).
    ctx_->thread_count = 0;  // one per core (FFmpeg caps the automatic count)
    ctx_->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
  } else {
    ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
    ctx_->thread_count = 0;
    ctx_->thread_type = FF_THREAD_SLICE;  // slice threads add no latency (frame threads would)
  }
  int ret = avcodec_open2(ctx_, dec, nullptr);
  if (ret < 0) {
    error = "avcodec_open2: " + AvError(ret);
    Close();
    return false;
  }
  codec_ = codec;
  hw_active_ = hw;
  return true;
}

bool StreamDecoder::Begin(Pnx::Media::VideoCodecType codec, std::string& error) {
  have_last_output_ = false;  // a new run of packets: its first picture is always returned
  if (ctx_ && codec == codec_ && mode_ == opened_mode_ && threading_ == opened_threading_) {
    avcodec_flush_buffers(ctx_);
    return true;
  }
  opened_mode_ = mode_;
  opened_threading_ = threading_;
  fallback_reason_.clear();
  if (mode_ == DecodeMode::Hardware) {
    std::string hw_error;
    if (Open(codec, true, hw_error))
      return true;
    fallback_reason_ = hw_error;  // fall back to software, keep the reason for the UI
  }
  return Open(codec, false, error);
}

bool StreamDecoder::ToYuv(AVFrame* frame, YuvFrame& out) {
  AVFrame* src = frame;
  if (frame->hw_frames_ctx) {
    const auto t0 = Clock::now();
    av_frame_unref(sw_frame_);
    const int ret = av_hwframe_transfer_data(sw_frame_, frame, 0);
    timing_.transfer += MsSince(t0);
    if (ret < 0)
      return false;
    src = sw_frame_;
    out.hardware = true;
  }
  struct CopyTimer {
    double& acc;
    Clock::time_point t0 = Clock::now();
    ~CopyTimer() { acc += MsSince(t0); }
  } copy_timer{timing_.copy};
  const int w = src->width, h = src->height;
  const int ch = (h + 1) / 2, cw = (w + 1) / 2;
  out.width = w;
  out.height = h;
  out.bt709 = ffmpeg::IsBt709(frame);
  out.full_range = src->color_range == AVCOL_RANGE_JPEG || src->format == AV_PIX_FMT_YUVJ420P;

  auto copy_rows = [](uint8_t* dst, int dst_pitch, const uint8_t* s, int s_pitch, int row_bytes, int rows) {
    for (int r = 0; r < rows; ++r)
      std::memcpy(dst + static_cast<size_t>(r) * dst_pitch, s + static_cast<size_t>(r) * s_pitch, row_bytes);
  };

  switch (src->format) {
    case AV_PIX_FMT_NV12:
    case AV_PIX_FMT_P010LE: {
      const int bps = src->format == AV_PIX_FMT_P010LE ? 2 : 1;
      out.p010 = bps == 2;
      out.y_pitch = w * bps;
      out.uv_pitch = cw * 2 * bps;
      out.y.resize(static_cast<size_t>(out.y_pitch) * h);
      out.uv.resize(static_cast<size_t>(out.uv_pitch) * ch);
      copy_rows(out.y.data(), out.y_pitch, src->data[0], src->linesize[0], out.y_pitch, h);
      copy_rows(out.uv.data(), out.uv_pitch, src->data[1], src->linesize[1], out.uv_pitch, ch);
      return true;
    }
    case AV_PIX_FMT_YUV420P:
    case AV_PIX_FMT_YUVJ420P: {  // interleave U and V into NV12
      out.p010 = false;
      out.y_pitch = w;
      out.uv_pitch = cw * 2;
      out.y.resize(static_cast<size_t>(w) * h);
      out.uv.resize(static_cast<size_t>(out.uv_pitch) * ch);
      copy_rows(out.y.data(), w, src->data[0], src->linesize[0], w, h);
      for (int r = 0; r < ch; ++r) {
        const uint8_t* u = src->data[1] + static_cast<size_t>(r) * src->linesize[1];
        const uint8_t* v = src->data[2] + static_cast<size_t>(r) * src->linesize[2];
        uint8_t* d = out.uv.data() + static_cast<size_t>(r) * out.uv_pitch;
        for (int c = 0; c < cw; ++c) {
          d[2 * c] = u[c];
          d[2 * c + 1] = v[c];
        }
      }
      return true;
    }
    case AV_PIX_FMT_YUV420P10LE: {  // 10-bit planar (SW HEVC Main10) -> P010 (value in the high bits)
      out.p010 = true;
      out.y_pitch = w * 2;
      out.uv_pitch = cw * 4;
      out.y.resize(static_cast<size_t>(out.y_pitch) * h);
      out.uv.resize(static_cast<size_t>(out.uv_pitch) * ch);
      for (int r = 0; r < h; ++r) {
        const uint16_t* s = reinterpret_cast<const uint16_t*>(src->data[0] + static_cast<size_t>(r) * src->linesize[0]);
        uint16_t* d = reinterpret_cast<uint16_t*>(out.y.data() + static_cast<size_t>(r) * out.y_pitch);
        for (int c = 0; c < w; ++c)
          d[c] = static_cast<uint16_t>(s[c] << 6);
      }
      for (int r = 0; r < ch; ++r) {
        const uint16_t* u = reinterpret_cast<const uint16_t*>(src->data[1] + static_cast<size_t>(r) * src->linesize[1]);
        const uint16_t* v = reinterpret_cast<const uint16_t*>(src->data[2] + static_cast<size_t>(r) * src->linesize[2]);
        uint16_t* d = reinterpret_cast<uint16_t*>(out.uv.data() + static_cast<size_t>(r) * out.uv_pitch);
        for (int c = 0; c < cw; ++c) {
          d[2 * c] = static_cast<uint16_t>(u[c] << 6);
          d[2 * c + 1] = static_cast<uint16_t>(v[c] << 6);
        }
      }
      return true;
    }
    default:
      return false;  // unsupported pixel format: the frame is skipped
  }
}

void StreamDecoder::Receive(std::vector<YuvFramePtr>& out) {
  while (true) {
    const auto t0 = Clock::now();
    int ret = avcodec_receive_frame(ctx_, frame_);
    timing_.decode += MsSince(t0);
    if (ret < 0)
      return;  // EAGAIN / EOF / error
    ++timing_.frames;
    const int64_t pts = frame_->pts != AV_NOPTS_VALUE ? frame_->pts : frame_->best_effort_timestamp;
    const uint64_t ts = pts > 0 ? static_cast<uint64_t>(pts) : 0;
    if (output_interval_ms_ > 0 && have_last_output_ && ts >= last_output_ms_ && ts < last_output_ms_ + output_interval_ms_) {
      ++timing_.not_output;  // decoded (keeps the reference chain), never shown: skip the GPU -> CPU copy
      av_frame_unref(frame_);
      continue;
    }
    auto f = std::make_shared<YuvFrame>();
    f->timestamp_ms = ts;
    if (ToYuv(frame_, *f)) {
      have_last_output_ = true;
      last_output_ms_ = ts;
      out.push_back(std::move(f));
    }
    av_frame_unref(frame_);
  }
}

bool StreamDecoder::Push(const uint8_t* data, size_t size, uint64_t timestamp_ms, std::vector<YuvFramePtr>& out, std::string& error) {
  if (!ctx_) {
    error = "decoder not open";
    return false;
  }
  if (!data || size == 0)
    return true;
  av_packet_unref(packet_);
  if (av_new_packet(packet_, static_cast<int>(size)) < 0) {
    error = "av_new_packet failed";
    return false;
  }
  std::memcpy(packet_->data, data, size);
  packet_->pts = static_cast<int64_t>(timestamp_ms);
  packet_->dts = static_cast<int64_t>(timestamp_ms);
  const auto t_send = Clock::now();
  int ret = avcodec_send_packet(ctx_, packet_);
  timing_.decode += MsSince(t_send);
  if (ret == AVERROR(EAGAIN)) {  // output full: drain, then retry once
    Receive(out);
    ret = avcodec_send_packet(ctx_, packet_);
  }
  Receive(out);
  if (ret < 0 && ret != AVERROR(EAGAIN)) {
    error = "avcodec_send_packet: " + AvError(ret);
    return false;  // corrupt packet: the caller may continue with the next one
  }
  return true;
}

void StreamDecoder::Drain(std::vector<YuvFramePtr>& out) {
  if (!ctx_)
    return;
  avcodec_send_packet(ctx_, nullptr);
  Receive(out);
  avcodec_flush_buffers(ctx_);
}

}  // namespace tester
