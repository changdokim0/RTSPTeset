#include "tester/gpu_yuv_converter.h"

#include <d3dcompiler.h>

#include <cstring>

#include "tester/stream_decoder.h"
#include "tester/yuv_convert.h"

namespace tester {

namespace {

template <typename T>
void SafeRelease(T*& p) {
  if (p) {
    p->Release();
    p = nullptr;
  }
}

const char kShader[] = R"(
cbuffer Params : register(b0) {
  float4 row0;
  float4 row1;
  float4 row2;
  float4 offset;
};
Texture2D texY : register(t0);
Texture2D texUV : register(t1);
SamplerState smp : register(s0);

struct VSOut {
  float4 pos : SV_POSITION;
  float2 uv : TEXCOORD0;
};

VSOut vs_main(uint id : SV_VertexID) {
  VSOut o;
  float2 uv = float2((id << 1) & 2, id & 2);  // full-screen triangle
  o.uv = uv;
  o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
  return o;
}

float4 ps_main(VSOut i) : SV_TARGET {
  float3 yuv = float3(texY.Sample(smp, i.uv).r, texUV.Sample(smp, i.uv).rg) - offset.xyz;
  float3 rgb = float3(dot(row0.xyz, yuv), dot(row1.xyz, yuv), dot(row2.xyz, yuv));
  return float4(saturate(rgb), 1.0);
}
)";

struct ShaderParams {
  float row0[4];
  float row1[4];
  float row2[4];
  float offset[4];
};

bool Compile(const char* entry, const char* target, ID3DBlob** blob, std::string& error) {
  ID3DBlob* err = nullptr;
  HRESULT hr = D3DCompile(kShader, sizeof(kShader) - 1, "yuv_to_rgb", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                          blob, &err);
  if (FAILED(hr)) {
    error = std::string("shader compile failed: ") + (err ? static_cast<const char*>(err->GetBufferPointer()) : "");
    SafeRelease(err);
    return false;
  }
  SafeRelease(err);
  return true;
}

}  // namespace

GpuYuvConverter::~GpuYuvConverter() { Release(); }

void GpuYuvConverter::Release() {
  SafeRelease(up_y_srv_);
  SafeRelease(up_uv_srv_);
  SafeRelease(up_y_);
  SafeRelease(up_uv_);
  up_w_ = up_h_ = 0;
  SafeRelease(rgb_srv_);
  SafeRelease(rgb_rtv_);
  SafeRelease(rgb_tex_);
  rgb_w_ = rgb_h_ = 0;
  SafeRelease(uv_srv_);
  SafeRelease(y_srv_);
  SafeRelease(yuv_tex_);
  yuv_fmt_ = DXGI_FORMAT_UNKNOWN;
  yuv_w_ = yuv_h_ = 0;
  SafeRelease(cb_);
  SafeRelease(sampler_);
  SafeRelease(ps_);
  SafeRelease(vs_);
  pipeline_device_ = nullptr;
}

bool GpuYuvConverter::EnsurePipeline(ID3D11Device* device, std::string& error) {
  if (pipeline_device_ == device && vs_)
    return true;
  Release();
  ID3DBlob* vsb = nullptr;
  ID3DBlob* psb = nullptr;
  if (!Compile("vs_main", "vs_4_0", &vsb, error))
    return false;
  if (!Compile("ps_main", "ps_4_0", &psb, error)) {
    SafeRelease(vsb);
    return false;
  }
  HRESULT hr = device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_);
  if (SUCCEEDED(hr))
    hr = device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps_);
  SafeRelease(vsb);
  SafeRelease(psb);
  if (FAILED(hr)) {
    error = "CreateShader failed";
    Release();
    return false;
  }

  D3D11_SAMPLER_DESC sd = {};
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;  // bilinear chroma upsampling
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sd.MaxLOD = D3D11_FLOAT32_MAX;
  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = sizeof(ShaderParams);
  bd.Usage = D3D11_USAGE_DEFAULT;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  if (FAILED(device->CreateSamplerState(&sd, &sampler_)) || FAILED(device->CreateBuffer(&bd, nullptr, &cb_))) {
    error = "CreateSamplerState/CreateBuffer failed";
    Release();
    return false;
  }
  pipeline_device_ = device;
  return true;
}

bool GpuYuvConverter::EnsureYuvTexture(ID3D11Device* device, int w, int h, DXGI_FORMAT fmt, std::string& error) {
  if (yuv_tex_ && yuv_w_ == w && yuv_h_ == h && yuv_fmt_ == fmt)
    return true;
  SafeRelease(uv_srv_);
  SafeRelease(y_srv_);
  SafeRelease(yuv_tex_);

  D3D11_TEXTURE2D_DESC td = {};
  td.Width = static_cast<UINT>(w);
  td.Height = static_cast<UINT>(h);
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = fmt;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(device->CreateTexture2D(&td, nullptr, &yuv_tex_))) {
    error = "GPU does not support shader access to this YUV format";
    return false;
  }
  const bool p010 = fmt == DXGI_FORMAT_P010;
  D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
  sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  sv.Texture2D.MipLevels = 1;
  sv.Format = p010 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;  // luma plane
  HRESULT hr = device->CreateShaderResourceView(yuv_tex_, &sv, &y_srv_);
  sv.Format = p010 ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;  // interleaved chroma plane
  if (SUCCEEDED(hr))
    hr = device->CreateShaderResourceView(yuv_tex_, &sv, &uv_srv_);
  if (FAILED(hr)) {
    error = "CreateShaderResourceView on YUV texture failed";
    SafeRelease(uv_srv_);
    SafeRelease(y_srv_);
    SafeRelease(yuv_tex_);
    return false;
  }
  yuv_w_ = w;
  yuv_h_ = h;
  yuv_fmt_ = fmt;
  return true;
}

bool GpuYuvConverter::EnsureRgbTarget(ID3D11Device* device, int w, int h, std::string& error) {
  if (rgb_tex_ && rgb_w_ == w && rgb_h_ == h)
    return true;
  SafeRelease(rgb_srv_);
  SafeRelease(rgb_rtv_);
  SafeRelease(rgb_tex_);
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = static_cast<UINT>(w);
  td.Height = static_cast<UINT>(h);
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(device->CreateTexture2D(&td, nullptr, &rgb_tex_)) || FAILED(device->CreateRenderTargetView(rgb_tex_, nullptr, &rgb_rtv_)) ||
      FAILED(device->CreateShaderResourceView(rgb_tex_, nullptr, &rgb_srv_))) {
    error = "creating BGRA render target failed";
    SafeRelease(rgb_srv_);
    SafeRelease(rgb_rtv_);
    SafeRelease(rgb_tex_);
    return false;
  }
  rgb_w_ = w;
  rgb_h_ = h;
  return true;
}

bool GpuYuvConverter::Convert(ID3D11Device* device, ID3D11DeviceContext* context, const GpuFrame& frame, std::string& error) {
  if (!device || !context || !frame.texture || frame.width <= 1 || frame.height <= 1) {
    error = "invalid GPU frame";
    return false;
  }
  // 4:2:0 surfaces need even dimensions for the copy box.
  const int w = frame.width & ~1;
  const int h = frame.height & ~1;
  if (!EnsurePipeline(device, error) || !EnsureYuvTexture(device, w, h, frame.format, error) || !EnsureRgbTarget(device, w, h, error))
    return false;

  // 1) decoder array slice -> our shader-readable YUV texture (GPU copy)
  D3D11_BOX box = {0, 0, 0, static_cast<UINT>(w), static_cast<UINT>(h), 1};
  context->CopySubresourceRegion(yuv_tex_, 0, 0, 0, 0, frame.texture, frame.array_index, &box);

  // 2) YUV -> BGRA with the matrix matching the stream
  Draw(context, y_srv_, uv_srv_, w, h, frame.full_range, frame.bt709);
  return true;
}

void GpuYuvConverter::Draw(ID3D11DeviceContext* context, ID3D11ShaderResourceView* y, ID3D11ShaderResourceView* uv, int w, int h,
                           bool full_range, bool bt709) {
  const YuvMatrix m = GetYuvMatrix(full_range, bt709);
  ShaderParams p = {};
  std::memcpy(p.row0, m.rows[0], sizeof(float) * 3);
  std::memcpy(p.row1, m.rows[1], sizeof(float) * 3);
  std::memcpy(p.row2, m.rows[2], sizeof(float) * 3);
  std::memcpy(p.offset, m.offset, sizeof(float) * 3);
  context->UpdateSubresource(cb_, 0, nullptr, &p, 0, 0);

  D3D11_VIEWPORT vp = {0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
  ID3D11ShaderResourceView* srvs[2] = {y, uv};
  context->IASetInputLayout(nullptr);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context->VSSetShader(vs_, nullptr, 0);
  context->PSSetShader(ps_, nullptr, 0);
  context->PSSetShaderResources(0, 2, srvs);
  context->PSSetSamplers(0, 1, &sampler_);
  context->PSSetConstantBuffers(0, 1, &cb_);
  context->RSSetState(nullptr);
  context->RSSetViewports(1, &vp);
  context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  context->OMSetDepthStencilState(nullptr, 0);
  context->OMSetRenderTargets(1, &rgb_rtv_, nullptr);
  context->Draw(3, 0);

  // Unbind so the textures can be reused / sampled by ImGui without hazards.
  ID3D11ShaderResourceView* null_srvs[2] = {nullptr, nullptr};
  context->PSSetShaderResources(0, 2, null_srvs);
  context->OMSetRenderTargets(0, nullptr, nullptr);
}

bool GpuYuvConverter::EnsureUploadTextures(ID3D11Device* device, int w, int h, bool p010, std::string& error) {
  if (up_y_ && up_w_ == w && up_h_ == h && up_p010_ == p010)
    return true;
  SafeRelease(up_y_srv_);
  SafeRelease(up_uv_srv_);
  SafeRelease(up_y_);
  SafeRelease(up_uv_);
  D3D11_TEXTURE2D_DESC td = {};
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DYNAMIC;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  td.Width = static_cast<UINT>(w);
  td.Height = static_cast<UINT>(h);
  td.Format = p010 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
  HRESULT hr = device->CreateTexture2D(&td, nullptr, &up_y_);
  td.Width = static_cast<UINT>((w + 1) / 2);
  td.Height = static_cast<UINT>((h + 1) / 2);
  td.Format = p010 ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
  if (SUCCEEDED(hr))
    hr = device->CreateTexture2D(&td, nullptr, &up_uv_);
  if (SUCCEEDED(hr))
    hr = device->CreateShaderResourceView(up_y_, nullptr, &up_y_srv_);
  if (SUCCEEDED(hr))
    hr = device->CreateShaderResourceView(up_uv_, nullptr, &up_uv_srv_);
  if (FAILED(hr)) {
    error = "creating upload textures failed";
    SafeRelease(up_y_srv_);
    SafeRelease(up_uv_srv_);
    SafeRelease(up_y_);
    SafeRelease(up_uv_);
    return false;
  }
  up_w_ = w;
  up_h_ = h;
  up_p010_ = p010;
  return true;
}

bool GpuYuvConverter::ConvertFrame(ID3D11Device* device, ID3D11DeviceContext* context, const YuvFrame& frame, std::string& error) {
  if (!device || !context || frame.width <= 0 || frame.height <= 0 || frame.y.empty() || frame.uv.empty()) {
    error = "invalid frame";
    return false;
  }
  const int w = frame.width, h = frame.height;
  if (!EnsurePipeline(device, error) || !EnsureUploadTextures(device, w, h, frame.p010, error) || !EnsureRgbTarget(device, w, h, error))
    return false;
  auto upload = [&](ID3D11Texture2D* tex, const std::vector<uint8_t>& src, int pitch, int rows) {
    D3D11_MAPPED_SUBRESOURCE map = {};
    if (FAILED(context->Map(tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
      return false;
    for (int r = 0; r < rows; ++r)
      std::memcpy(static_cast<uint8_t*>(map.pData) + static_cast<size_t>(r) * map.RowPitch, src.data() + static_cast<size_t>(r) * pitch, pitch);
    context->Unmap(tex, 0);
    return true;
  };
  if (!upload(up_y_, frame.y, frame.y_pitch, h) || !upload(up_uv_, frame.uv, frame.uv_pitch, (h + 1) / 2)) {
    error = "texture upload failed";
    return false;
  }
  Draw(context, up_y_srv_, up_uv_srv_, w, h, frame.full_range, frame.bt709);
  return true;
}

bool GpuYuvConverter::ReadBack(ID3D11Device* device, ID3D11DeviceContext* context, std::vector<uint8_t>& bgra) const {
  if (!rgb_tex_)
    return false;
  D3D11_TEXTURE2D_DESC td = {};
  rgb_tex_->GetDesc(&td);
  td.Usage = D3D11_USAGE_STAGING;
  td.BindFlags = 0;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ID3D11Texture2D* staging = nullptr;
  if (FAILED(device->CreateTexture2D(&td, nullptr, &staging)))
    return false;
  context->CopyResource(staging, rgb_tex_);
  D3D11_MAPPED_SUBRESOURCE map = {};
  bool ok = SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &map));
  if (ok) {
    bgra.resize(static_cast<size_t>(rgb_w_) * rgb_h_ * 4);
    for (int y = 0; y < rgb_h_; ++y)
      std::memcpy(bgra.data() + static_cast<size_t>(y) * rgb_w_ * 4, static_cast<const uint8_t*>(map.pData) + static_cast<size_t>(y) * map.RowPitch,
                  static_cast<size_t>(rgb_w_) * 4);
    context->Unmap(staging, 0);
  }
  staging->Release();
  return ok;
}

}  // namespace tester
