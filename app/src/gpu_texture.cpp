#include "gpu_texture.h"

bool GpuTexture::Upload(ID3D11Device* device, const uint8_t* bgra, int width, int height) {
  Release();
  if (!device || !bgra || width <= 0 || height <= 0)
    return false;

  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = static_cast<UINT>(width);
  desc.Height = static_cast<UINT>(height);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

  D3D11_SUBRESOURCE_DATA init = {};
  init.pSysMem = bgra;
  init.SysMemPitch = static_cast<UINT>(width) * 4;

  ID3D11Texture2D* tex = nullptr;
  if (FAILED(device->CreateTexture2D(&desc, &init, &tex)))
    return false;

  D3D11_SHADER_RESOURCE_VIEW_DESC srv = {};
  srv.Format = desc.Format;
  srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  srv.Texture2D.MipLevels = 1;
  HRESULT hr = device->CreateShaderResourceView(tex, &srv, &srv_);
  tex->Release();
  if (FAILED(hr)) {
    srv_ = nullptr;
    return false;
  }
  width_ = width;
  height_ = height;
  return true;
}

void GpuTexture::Release() {
  if (srv_) {
    srv_->Release();
    srv_ = nullptr;
  }
  width_ = height_ = 0;
}
