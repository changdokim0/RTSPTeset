#pragma once
// Converts a D3D11 decoder surface (NV12 / P010 array slice) into a BGRA texture with a
// pixel shader. Everything stays on the GPU: slice copy -> shader -> render target.
// Must be called on the thread that owns the immediate context (the UI thread).

#include <d3d11.h>

#include <cstdint>
#include <string>
#include <vector>

#include "tester/frame_decoder.h"

namespace tester {

class GpuYuvConverter {
 public:
  GpuYuvConverter() = default;
  ~GpuYuvConverter();
  GpuYuvConverter(const GpuYuvConverter&) = delete;
  GpuYuvConverter& operator=(const GpuYuvConverter&) = delete;

  bool Convert(ID3D11Device* device, ID3D11DeviceContext* context, const GpuFrame& frame, std::string& error);
  // CPU NV12 / P010 frame (playback): planes are uploaded to dynamic textures, then converted the same way.
  bool ConvertFrame(ID3D11Device* device, ID3D11DeviceContext* context, const struct YuvFrame& frame, std::string& error);

  ID3D11ShaderResourceView* Srv() const { return rgb_srv_; }  // BGRA result
  int Width() const { return rgb_w_; }
  int Height() const { return rgb_h_; }
  bool Valid() const { return rgb_srv_ != nullptr; }

  // Copies the BGRA result back to the CPU (tests / snapshots).
  bool ReadBack(ID3D11Device* device, ID3D11DeviceContext* context, std::vector<uint8_t>& bgra) const;

  void Release();

 private:
  bool EnsurePipeline(ID3D11Device* device, std::string& error);
  bool EnsureYuvTexture(ID3D11Device* device, int w, int h, DXGI_FORMAT fmt, std::string& error);
  bool EnsureRgbTarget(ID3D11Device* device, int w, int h, std::string& error);
  bool EnsureUploadTextures(ID3D11Device* device, int w, int h, bool p010, std::string& error);
  void Draw(ID3D11DeviceContext* context, ID3D11ShaderResourceView* y, ID3D11ShaderResourceView* uv, int w, int h, bool full_range, bool bt709);

  // CPU upload path (playback)
  ID3D11Texture2D* up_y_ = nullptr;
  ID3D11Texture2D* up_uv_ = nullptr;
  ID3D11ShaderResourceView* up_y_srv_ = nullptr;
  ID3D11ShaderResourceView* up_uv_srv_ = nullptr;
  int up_w_ = 0, up_h_ = 0;
  bool up_p010_ = false;

  ID3D11Device* pipeline_device_ = nullptr;  // not owned; resources are recreated if it changes
  ID3D11VertexShader* vs_ = nullptr;
  ID3D11PixelShader* ps_ = nullptr;
  ID3D11SamplerState* sampler_ = nullptr;
  ID3D11Buffer* cb_ = nullptr;

  ID3D11Texture2D* yuv_tex_ = nullptr;
  ID3D11ShaderResourceView* y_srv_ = nullptr;
  ID3D11ShaderResourceView* uv_srv_ = nullptr;
  DXGI_FORMAT yuv_fmt_ = DXGI_FORMAT_UNKNOWN;
  int yuv_w_ = 0, yuv_h_ = 0;

  ID3D11Texture2D* rgb_tex_ = nullptr;
  ID3D11RenderTargetView* rgb_rtv_ = nullptr;
  ID3D11ShaderResourceView* rgb_srv_ = nullptr;
  int rgb_w_ = 0, rgb_h_ = 0;
};

}  // namespace tester
