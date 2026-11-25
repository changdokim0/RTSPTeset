#include "ffmpeg_common.h"

#include <d3d10.h>  // ID3D10Multithread

extern "C" {
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/pixdesc.h>
}

namespace tester::ffmpeg {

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

bool IsBt709(const AVFrame* f) {
  if (f->colorspace == AVCOL_SPC_BT709)
    return true;
  if (f->colorspace == AVCOL_SPC_UNSPECIFIED)
    return f->height >= 720;  // common convention for untagged HD streams
  return false;
}

AVPixelFormat GetD3D11Format(AVCodecContext* ctx, const AVPixelFormat* fmts) {
  for (const AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p) {
    if (*p == AV_PIX_FMT_D3D11)
      return *p;
  }
  return avcodec_default_get_format(ctx, fmts);
}

bool HasD3D11VA(Pnx::Media::VideoCodecType codec) {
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

bool CreateD3D11VADevice(ID3D11Device* device, AVBufferRef** out, std::string& error) {
  *out = nullptr;
  if (!device) {
    error = "no D3D11 device";
    return false;
  }
  ID3D11DeviceContext* immediate = nullptr;
  device->GetImmediateContext(&immediate);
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
  device->AddRef();  // released by FFmpeg when the device context is freed
  d3d->device = device;
  int ret = av_hwdevice_ctx_init(ref);
  if (ret < 0) {
    av_buffer_unref(&ref);
    error = "D3D11VA init failed (" + AvError(ret) + "). Was the device created with VIDEO_SUPPORT?";
    return false;
  }
  *out = ref;
  return true;
}

}  // namespace tester::ffmpeg
