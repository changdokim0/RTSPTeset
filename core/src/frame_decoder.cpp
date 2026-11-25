#include "tester/frame_decoder.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
}

#include "ffmpeg_common.h"
#include "tester/yuv_convert.h"

namespace tester {

using ffmpeg::AvError;
using ffmpeg::GetD3D11Format;
using ffmpeg::IsBt709;
using ffmpeg::PixFmtName;
using ffmpeg::ToCodecId;

FrameDecoder::~FrameDecoder() {
  CloseCodec();
  av_buffer_unref(&hw_device_);
}

bool FrameDecoder::IsSupported(Pnx::Media::VideoCodecType codec) {
  AVCodecID id = ToCodecId(codec);
  return id != AV_CODEC_ID_NONE && avcodec_find_decoder(id) != nullptr;
}

bool FrameDecoder::HasD3D11VA(Pnx::Media::VideoCodecType codec) { return ffmpeg::HasD3D11VA(codec); }

void FrameDecoder::SetMode(DecodeMode mode, ID3D11Device* device) {
  if (device != device_) {
    CloseCodec();
    av_buffer_unref(&hw_device_);
    device_ = device;
  }
  mode_ = mode;
}

void FrameDecoder::CloseCodec() {
  av_frame_free(&sw_frame_);
  av_frame_free(&target_);
  av_frame_free(&frame_);
  av_packet_free(&packet_);
  avcodec_free_context(&ctx_);
  ctx_hw_ = false;
  codec_ = Pnx::Media::VideoCodecType::Unknown;
}

bool FrameDecoder::EnsureHwDevice(std::string& error) {
  if (hw_device_)
    return true;
  return ffmpeg::CreateD3D11VADevice(device_, &hw_device_, error);
}

bool FrameDecoder::Open(Pnx::Media::VideoCodecType codec, bool hw, std::string& error) {
  CloseCodec();
  const AVCodec* dec = avcodec_find_decoder(ToCodecId(codec));
  if (!dec) {
    error = std::string("no FFmpeg decoder for codec ") + std::to_string(static_cast<int>(codec));
    return false;
  }
  if (hw) {
    if (!HasD3D11VA(codec)) {
      error = std::string("FFmpeg has no D3D11VA decoder for ") + dec->name;
      return false;
    }
    if (!EnsureHwDevice(error))
      return false;
  }
  ctx_ = avcodec_alloc_context3(dec);
  packet_ = av_packet_alloc();
  frame_ = av_frame_alloc();
  target_ = av_frame_alloc();
  sw_frame_ = av_frame_alloc();
  if (!ctx_ || !packet_ || !frame_ || !target_ || !sw_frame_) {
    error = "out of memory";
    CloseCodec();
    return false;
  }
  if (hw) {
    ctx_->hw_device_ctx = av_buffer_ref(hw_device_);
    ctx_->get_format = GetD3D11Format;
    ctx_->extra_hw_frames = 4;  // the UI may hold a surface while the next GOP decodes
  } else {
    ctx_->thread_count = 0;  // auto
  }
  int ret = avcodec_open2(ctx_, dec, nullptr);
  if (ret < 0) {
    error = "avcodec_open2: " + AvError(ret);
    CloseCodec();
    return false;
  }
  codec_ = codec;
  ctx_hw_ = hw;
  return true;
}

bool FrameDecoder::ToCpuImage(AVFrame* frame, DecodedImage& out, std::string& error) {
  AVFrame* src = frame;
  if (frame->hw_frames_ctx) {
    av_frame_unref(sw_frame_);
    int ret = av_hwframe_transfer_data(sw_frame_, frame, 0);
    if (ret < 0) {
      error = "av_hwframe_transfer_data: " + AvError(ret);
      return false;
    }
    src = sw_frame_;
  }
  const auto fmt = static_cast<AVPixelFormat>(src->format);
  out.pixel_format = PixFmtName(fmt);

  YuvPlanes planes;
  planes.width = src->width;
  planes.height = src->height;
  planes.y = src->data[0];
  planes.y_stride = src->linesize[0];
  planes.bt709 = IsBt709(frame);
  switch (fmt) {
    case AV_PIX_FMT_YUV420P:
    case AV_PIX_FMT_YUVJ420P:
      planes.layout = YuvLayout::I420;
      planes.u = src->data[1];
      planes.v = src->data[2];
      planes.u_stride = src->linesize[1];
      planes.v_stride = src->linesize[2];
      planes.full_range = fmt == AV_PIX_FMT_YUVJ420P || src->color_range == AVCOL_RANGE_JPEG;
      break;
    case AV_PIX_FMT_NV12:
      planes.layout = YuvLayout::NV12;
      planes.u = src->data[1];
      planes.u_stride = src->linesize[1];
      planes.full_range = src->color_range == AVCOL_RANGE_JPEG;
      break;
    default:
      error = "unsupported pixel format for SW preview: " + out.pixel_format;
      return false;
  }
  out.width = src->width;
  out.height = src->height;
  out.hardware = false;
  out.bt709 = planes.bt709;
  out.full_range = planes.full_range;
  if (!ConvertToBgra(planes, out.bgra)) {
    error = "YUV conversion failed";
    return false;
  }
  return true;
}

bool FrameDecoder::ToGpuFrame(AVFrame* frame, DecodedImage& out, std::string& error) {
  if (frame->format != AV_PIX_FMT_D3D11 || !frame->hw_frames_ctx) {
    error = "decoder did not output D3D11 surfaces (got " + PixFmtName(frame->format) + ")";
    return false;
  }
  const auto* frames = reinterpret_cast<const AVHWFramesContext*>(frame->hw_frames_ctx->data);
  DXGI_FORMAT dxgi = DXGI_FORMAT_UNKNOWN;
  if (frames->sw_format == AV_PIX_FMT_NV12)
    dxgi = DXGI_FORMAT_NV12;
  else if (frames->sw_format == AV_PIX_FMT_P010)
    dxgi = DXGI_FORMAT_P010;
  else {
    error = "unsupported D3D11 surface format " + PixFmtName(frames->sw_format);
    return false;
  }
  AVFrame* keep = av_frame_clone(frame);  // keeps the surface out of the pool while displayed
  if (!keep) {
    error = "av_frame_clone failed";
    return false;
  }
  out.hardware = true;
  out.width = keep->width;
  out.height = keep->height;
  out.pixel_format = "d3d11 (" + PixFmtName(frames->sw_format) + ")";
  out.full_range = keep->color_range == AVCOL_RANGE_JPEG;
  out.bt709 = IsBt709(keep);
  out.gpu.texture = reinterpret_cast<ID3D11Texture2D*>(keep->data[0]);
  out.gpu.array_index = static_cast<unsigned>(reinterpret_cast<intptr_t>(keep->data[1]));
  out.gpu.format = dxgi;
  out.gpu.width = keep->width;
  out.gpu.height = keep->height;
  out.gpu.full_range = out.full_range;
  out.gpu.bt709 = out.bt709;
  out.gpu.keep_alive = std::shared_ptr<void>(keep, [](void* p) {
    AVFrame* f = static_cast<AVFrame*>(p);
    av_frame_free(&f);
  });
  return true;
}

bool FrameDecoder::Decode(Pnx::Media::VideoCodecType codec, bool hw, const std::vector<PacketView>& chain, DecodedImage& out,
                          std::string& error) {
  if (!ctx_ || codec != codec_ || hw != ctx_hw_) {
    if (!Open(codec, hw, error))
      return false;
  }
  avcodec_flush_buffers(ctx_);
  av_frame_unref(target_);

  const int64_t target_pts = static_cast<int64_t>(chain.size() - 1);
  bool got_target = false;
  bool got_any = false;
  std::string last_err;

  auto drain = [&]() {
    while (true) {
      int ret = avcodec_receive_frame(ctx_, frame_);
      if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
        return;
      if (ret < 0) {
        last_err = "avcodec_receive_frame: " + AvError(ret);
        return;
      }
      int64_t pts = frame_->pts != AV_NOPTS_VALUE ? frame_->pts : frame_->best_effort_timestamp;
      // Keep the frame of the last packet; until then keep the latest frame as a fallback.
      if (!got_target) {
        av_frame_unref(target_);
        av_frame_move_ref(target_, frame_);
        got_any = true;
        got_target = (pts == target_pts);
      } else {
        av_frame_unref(frame_);
      }
    }
  };

  for (size_t i = 0; i < chain.size(); ++i) {
    if (!chain[i].data || chain[i].size == 0)
      continue;
    av_packet_unref(packet_);
    if (av_new_packet(packet_, static_cast<int>(chain[i].size)) < 0) {
      error = "av_new_packet failed";
      return false;
    }
    memcpy(packet_->data, chain[i].data, chain[i].size);
    packet_->pts = static_cast<int64_t>(i);
    packet_->dts = static_cast<int64_t>(i);
    int ret = avcodec_send_packet(ctx_, packet_);
    if (ret < 0 && ret != AVERROR(EAGAIN))
      last_err = "avcodec_send_packet(#" + std::to_string(i) + "): " + AvError(ret);
    drain();
  }
  avcodec_send_packet(ctx_, nullptr);  // flush delayed frames
  drain();
  avcodec_flush_buffers(ctx_);  // leave the decoder reusable

  if (!got_any) {
    error = last_err.empty() ? "decoder produced no frame" : last_err;
    return false;
  }
  const bool ok = hw ? ToGpuFrame(target_, out, error) : ToCpuImage(target_, out, error);
  av_frame_unref(target_);
  if (!ok)
    return false;
  if (!got_target)
    error = "warning: target frame not matched, showing latest decoded frame";
  return true;
}

bool FrameDecoder::DecodeChain(Pnx::Media::VideoCodecType codec, const std::vector<PacketView>& chain, DecodedImage& out,
                               std::string& error) {
  out = DecodedImage{};
  error.clear();
  if (chain.empty()) {
    error = "empty decode chain";
    return false;
  }
  if (mode_ == DecodeMode::Hardware) {
    std::string hw_error;
    if (Decode(codec, true, chain, out, hw_error)) {
      error = hw_error;  // possible warning
      return true;
    }
    out = DecodedImage{};
    if (!Decode(codec, false, chain, out, error))
      return false;
    out.fallback_reason = hw_error;
    return true;
  }
  return Decode(codec, false, chain, out, error);
}

}  // namespace tester
