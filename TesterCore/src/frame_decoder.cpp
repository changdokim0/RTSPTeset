#include "tester/frame_decoder.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
}

#include "tester/yuv_convert.h"

namespace tester {

namespace {

AVCodecID ToCodecId(Pnx::Media::VideoCodecType codec) {
  using Pnx::Media::VideoCodecType;
  switch (codec) {
    case VideoCodecType::H264: return AV_CODEC_ID_H264;
    case VideoCodecType::H265: return AV_CODEC_ID_HEVC;
    case VideoCodecType::MJPEG: return AV_CODEC_ID_MJPEG;
    case VideoCodecType::MPEG4: return AV_CODEC_ID_MPEG4;
    case VideoCodecType::VP8: return AV_CODEC_ID_VP8;
    case VideoCodecType::VP9: return AV_CODEC_ID_VP9;
    case VideoCodecType::AV1: return AV_CODEC_ID_AV1;
    case VideoCodecType::GIF: return AV_CODEC_ID_GIF;
    default: return AV_CODEC_ID_NONE;
  }
}

std::string AvError(int err) {
  char buf[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(err, buf, sizeof(buf));
  return buf;
}

// The hardware pixel format chosen at Open() time is stored in ctx->opaque.
AVPixelFormat GetFormat(AVCodecContext* ctx, const AVPixelFormat* fmts) {
  const auto wanted = static_cast<AVPixelFormat>(reinterpret_cast<intptr_t>(ctx->opaque));
  for (const AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p) {
    if (*p == wanted)
      return *p;
  }
  return avcodec_default_get_format(ctx, fmts);  // falls back to a software format
}

}  // namespace

FrameDecoder::~FrameDecoder() { Close(); }

bool FrameDecoder::IsSupported(Pnx::Media::VideoCodecType codec) {
  AVCodecID id = ToCodecId(codec);
  return id != AV_CODEC_ID_NONE && avcodec_find_decoder(id) != nullptr;
}

void FrameDecoder::Close() {
  av_frame_free(&sw_frame_);
  av_frame_free(&target_);
  av_frame_free(&frame_);
  av_packet_free(&packet_);
  avcodec_free_context(&ctx_);
  av_buffer_unref(&hw_device_);
  hw_active_ = false;
  codec_ = Pnx::Media::VideoCodecType::Unknown;
}

bool FrameDecoder::Open(Pnx::Media::VideoCodecType codec, bool try_hw, std::string& error) {
  Close();
  const AVCodec* dec = avcodec_find_decoder(ToCodecId(codec));
  if (!dec) {
    error = std::string("no FFmpeg decoder for ") + std::to_string(static_cast<int>(codec));
    return false;
  }
  ctx_ = avcodec_alloc_context3(dec);
  packet_ = av_packet_alloc();
  frame_ = av_frame_alloc();
  target_ = av_frame_alloc();
  sw_frame_ = av_frame_alloc();
  if (!ctx_ || !packet_ || !frame_ || !target_ || !sw_frame_) {
    error = "out of memory";
    Close();
    return false;
  }

  if (try_hw) {
    for (int i = 0;; ++i) {
      const AVCodecHWConfig* cfg = avcodec_get_hw_config(dec, i);
      if (!cfg)
        break;
      if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && cfg->device_type == AV_HWDEVICE_TYPE_D3D11VA) {
        if (av_hwdevice_ctx_create(&hw_device_, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0) >= 0) {
          ctx_->hw_device_ctx = av_buffer_ref(hw_device_);
          ctx_->opaque = reinterpret_cast<void*>(static_cast<intptr_t>(cfg->pix_fmt));
          ctx_->get_format = GetFormat;
          hw_active_ = true;
        }
        break;
      }
    }
  }
  if (!hw_active_)
    ctx_->thread_count = 0;  // auto

  int ret = avcodec_open2(ctx_, dec, nullptr);
  if (ret < 0) {
    error = "avcodec_open2: " + AvError(ret);
    Close();
    return false;
  }
  codec_ = codec;
  return true;
}

bool FrameDecoder::ToImage(AVFrame* frame, DecodedImage& out, std::string& error) {
  AVFrame* src = frame;
  out.hardware = false;
  if (frame->hw_frames_ctx) {
    av_frame_unref(sw_frame_);
    int ret = av_hwframe_transfer_data(sw_frame_, frame, 0);
    if (ret < 0) {
      error = "av_hwframe_transfer_data: " + AvError(ret);
      return false;
    }
    src = sw_frame_;
    out.hardware = true;
  }

  const auto fmt = static_cast<AVPixelFormat>(src->format);
  const char* name = av_get_pix_fmt_name(fmt);
  out.pixel_format = name ? name : "unknown";

  YuvPlanes planes;
  planes.width = src->width;
  planes.height = src->height;
  planes.y = src->data[0];
  planes.y_stride = src->linesize[0];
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
      error = "unsupported pixel format for preview: " + out.pixel_format;
      return false;
  }
  out.width = src->width;
  out.height = src->height;
  if (!ConvertToBgra(planes, out.bgra)) {
    error = "YUV conversion failed";
    return false;
  }
  return true;
}

bool FrameDecoder::DecodeChain(Pnx::Media::VideoCodecType codec, const std::vector<PacketView>& chain, DecodedImage& out,
                               std::string& error) {
  if (chain.empty()) {
    error = "empty decode chain";
    return false;
  }
  const bool want_hw = hw_enabled_ && !hw_failed_;
  if (!ctx_ || codec != codec_ || want_hw != hw_active_) {
    if (!Open(codec, want_hw, error))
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
      // Keep the frame matching the last packet; otherwise keep the latest frame as a fallback.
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
  avcodec_flush_buffers(ctx_);           // leave the decoder reusable

  if (!got_any) {
    if (hw_active_) {
      // Retry once in software and remember that HW does not work here.
      hw_failed_ = true;
      return DecodeChain(codec, chain, out, error);
    }
    error = last_err.empty() ? "decoder produced no frame" : last_err;
    return false;
  }
  if (!ToImage(target_, out, error)) {
    if (hw_active_) {
      hw_failed_ = true;
      return DecodeChain(codec, chain, out, error);
    }
    return false;
  }
  if (!got_target)
    error = "warning: target frame not matched, showing latest decoded frame";
  return true;
}

}  // namespace tester
