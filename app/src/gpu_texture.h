#pragma once
#include <d3d11.h>

#include <cstdint>

// BGRA texture that ImGui can draw with ImGui::Image().
class GpuTexture {
 public:
  ~GpuTexture() { Release(); }
  bool Upload(ID3D11Device* device, const uint8_t* bgra, int width, int height);
  void Release();
  void* Id() const { return srv_; }
  int Width() const { return width_; }
  int Height() const { return height_; }
  bool Valid() const { return srv_ != nullptr; }

 private:
  ID3D11ShaderResourceView* srv_ = nullptr;
  int width_ = 0;
  int height_ = 0;
};
