#include "tester/frame_decoder.h"

#include <d3d10.h>  // ID3D10Multithread

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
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

std::string PixFmtName(int fmt) {
  const char* n = av_get_pix_fmt_name(static_cast<AVPixelFormat>(fmt));
  return n ? n : "unknown";
}

// Only offer the D3D11 surface format when it is available; otherwise let FFmpeg pick
// a software format (the decode is then reported as a HW failure).
AVPixelFormat GetD3D11Format(AVCodecContext* ctx, const AVPixelFormat* fmts) {
  for (const AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p) {
    if (*p == AV_PIX_FMT_D3D11)
      return *p;
  }
  return avcodec_default_get_format(ctx, fmts);
}

bool IsBt709(const AVFrame* f) {
  if (f->colorspace == AVCOL_SPC_BT709)
    return true;
  if (f->colorspace == AVCOL_SPC_UNSPECIFIED)
    return f->height >= 720;  // common convention for untagged HD streams
  return false;
}

}  // namespace

FrameDecoder::~FrameDecoder() {
  CloseCodec();
  av_buffer_unref(&hw_device_);
}

bool FrameDecoder::IsSupported(Pnx::Media::VideoCodecType codec) {
  AVCodecID id = ToCodecId(codec);
  return id != AV_CODEC_ID_NONE && avcodec_find_decoder(id) != nullptr;
}

bool FrameDecoder::HasD3D11VA(Pnx::Media::VideoCodecType codec) {
  const AVCodec* dec = avcodec_find_decoder(ToCodecId(codec));
  if (!dec)
    return false;
  for (int i = 0;; ++i) {
    const AVCodecHWConfig* cfg = avcodec_get_hw_config(dec, i);
    if (!cfg)
      return false;
    if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && cfg->device_type == AV_HWDEVICE_TYPE_D3D11VA)
      return true;
  }
}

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
  if (!device_) {
    error = "no D3D11 device";
    return false;
  }
  // FFmpeg decodes on our device from a worker thread while the UI renders on it:
  // serialize immediate-context access.
  ID3D11DeviceContext* immediate = nullptr;
  device_->GetImmediateContext(&immediate);
  if (immediate) {
    ID3D10Multithread* mt = nullptr;
    if (SUCCEEDED(immediate->QueryInterface(__uuidof(ID3D10Multithread), reinterpret_cast<void**>(&mt))) && mt) {
      mt->SetMultithreadProtected(TRUE);
      mt->Release();
    }
    immediate->Release();
  }

  AVBufferRef* ref = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
  if (!ref) {
    error = "av_hwdevice_ctx_alloc failed";
    return false;
  }
  auto* hwctx = reinterpret_cast<AVHWDeviceContext*>(ref->data);
  auto* d3d = static_cast<AVD3D11VADeviceContext*>(hwctx->hwctx);
  device_->AddRef();  // released by FFmpeg when the device context is freed
  d3d->device = device_;
  int ret = av_hwdevice_ctx_init(ref);
  if (ret < 0) {
    av_buffer_unref(&ref);
    error = "D3D11VA init failed (" + AvError(ret) + "). Was the device created with VIDEO_SUPPORT?";
    return false;
  }
  hw_device_ = ref;
  return true;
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
