#pragma once
// Internal FFmpeg helpers shared by FrameDecoder (peek) and StreamDecoder (playback).

#include <d3d11.h>

#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
}

#include "Pnx++/Media/MediaDefine.h"

namespace tester::ffmpeg {

AVCodecID ToCodecId(Pnx::Media::VideoCodecType codec);
std::string AvError(int err);
std::string PixFmtName(int fmt);
bool IsBt709(const AVFrame* f);
// get_format callback: picks AV_PIX_FMT_D3D11 when offered, otherwise FFmpeg's default (software).
AVPixelFormat GetD3D11Format(AVCodecContext* ctx, const AVPixelFormat* fmts);
bool HasD3D11VA(Pnx::Media::VideoCodecType codec);
// Wraps `device` (created with D3D11_CREATE_DEVICE_VIDEO_SUPPORT) in an FFmpeg D3D11VA device context
// and enables multithread protection on it (FFmpeg decodes on a worker thread while the UI renders).
bool CreateD3D11VADevice(ID3D11Device* device, AVBufferRef** out, std::string& error);

}  // namespace tester::ffmpeg
