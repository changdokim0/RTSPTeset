// BLAZE Archive Tester - Win32 + Direct3D 11 + Dear ImGui host.
// Based on the Dear ImGui example_win32_directx11 backend setup.

#include <Windows.h>
#include <d3d11.h>

#include <filesystem>
#include <string>

#include "app.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "resource.h"
#include "tester/time_util.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
IDXGISwapChain* g_swap_chain = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
bool g_occluded = false;
UINT g_resize_w = 0, g_resize_h = 0;

void CreateRenderTarget() {
  ID3D11Texture2D* back = nullptr;
  g_swap_chain->GetBuffer(0, IID_PPV_ARGS(&back));
  if (back) {
    g_device->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
  }
}

void CleanupRenderTarget() {
  if (g_rtv) {
    g_rtv->Release();
    g_rtv = nullptr;
  }
}

bool CreateDeviceD3D(HWND hwnd) {
  DXGI_SWAP_CHAIN_DESC sd = {};
  sd.BufferCount = 2;
  sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  sd.BufferDesc.RefreshRate.Numerator = 60;
  sd.BufferDesc.RefreshRate.Denominator = 1;
  sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
  sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sd.OutputWindow = hwnd;
  sd.SampleDesc.Count = 1;
  sd.Windowed = TRUE;
  sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
  D3D_FEATURE_LEVEL got;
  // VIDEO_SUPPORT: the same device is shared with FFmpeg's D3D11VA decoder (HW preview).
  const UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 2, D3D11_SDK_VERSION, &sd,
                                             &g_swap_chain, &g_device, &got, &g_context);
  if (FAILED(hr))  // driver without video support: plain device (HW preview falls back to SW)
    hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd, &g_swap_chain,
                                       &g_device, &got, &g_context);
  if (hr == DXGI_ERROR_UNSUPPORTED)  // no GPU: fall back to WARP
    hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd, &g_swap_chain,
                                       &g_device, &got, &g_context);
  if (FAILED(hr))
    return false;
  CreateRenderTarget();
  return true;
}

void CleanupDeviceD3D() {
  CleanupRenderTarget();
  if (g_swap_chain) { g_swap_chain->Release(); g_swap_chain = nullptr; }
  if (g_context) { g_context->Release(); g_context = nullptr; }
  if (g_device) { g_device->Release(); g_device = nullptr; }
}

LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
  if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam))
    return true;
  switch (msg) {
    case WM_SIZE:
      if (wparam == SIZE_MINIMIZED)
        return 0;
      g_resize_w = LOWORD(lparam);
      g_resize_h = HIWORD(lparam);
      return 0;
    case WM_SYSCOMMAND:
      if ((wparam & 0xfff0) == SC_KEYMENU)  // disable ALT application menu
        return 0;
      break;
    case WM_DESTROY:
      ::PostQuitMessage(0);
      return 0;
  }
  return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

void LoadFonts(float scale) {
  ImGuiIO& io = ImGui::GetIO();
  const float size = 16.0f * scale;
  // Malgun Gothic covers Korean paths/log text; fall back to the built-in font.
  wchar_t windir[MAX_PATH] = {};
  GetWindowsDirectoryW(windir, MAX_PATH);
  std::filesystem::path font = std::filesystem::path(windir) / L"Fonts" / L"malgun.ttf";
  if (std::filesystem::exists(font)) {
    std::string utf8 = tester::WideToUtf8(font.wstring());
    if (io.Fonts->AddFontFromFileTTF(utf8.c_str(), size, nullptr, io.Fonts->GetGlyphRangesKorean()))
      return;
  }
  ImFontConfig cfg;
  cfg.SizePixels = 13.0f * scale;
  io.Fonts->AddFontDefault(&cfg);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
  ImGui_ImplWin32_EnableDpiAwareness();
  const float dpi = ImGui_ImplWin32_GetDpiScaleForMonitor(::MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));

  WNDCLASSEXW wc = {sizeof(wc), CS_CLASSDC, WndProc, 0L, 0L, instance, ::LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP)), nullptr, nullptr,
                    nullptr, L"BlazeArchiveTester", ::LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP))};
  ::RegisterClassExW(&wc);
  HWND hwnd = ::CreateWindowW(wc.lpszClassName, L"BLAZE Archive Tester", WS_OVERLAPPEDWINDOW, 80, 60, static_cast<int>(1600 * dpi),
                              static_cast<int>(960 * dpi), nullptr, nullptr, instance, nullptr);
  if (!CreateDeviceD3D(hwnd)) {
    CleanupDeviceD3D();
    ::UnregisterClassW(wc.lpszClassName, instance);
    ::MessageBoxW(nullptr, L"Direct3D 11 device creation failed.", L"BLAZE Archive Tester", MB_ICONERROR);
    return 1;
  }
  ::ShowWindow(hwnd, SW_SHOWMAXIMIZED);
  ::UpdateWindow(hwnd);

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;  // keyboard nav stays off: the record tables use the arrow keys
  // Keep the layout next to the executable rather than in the working directory.
  static std::string ini_path = tester::WideToUtf8((tester::Settings::DefaultPath().parent_path() / L"imgui.ini").wstring());
  io.IniFilename = ini_path.c_str();

  ImGui::StyleColorsDark();
  ImGui::GetStyle().ScaleAllSizes(dpi);
  LoadFonts(dpi);
  ImGui_ImplWin32_Init(hwnd);
  ImGui_ImplDX11_Init(g_device, g_context);

  {
    App app(g_device, g_context);
    bool done = false;
    const float clear[4] = {0.10f, 0.10f, 0.11f, 1.0f};
    while (!done) {
      MSG msg;
      while (::PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
        if (msg.message == WM_QUIT)
          done = true;
      }
      if (done)
        break;
      if (g_occluded && g_swap_chain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
        ::Sleep(10);
        continue;
      }
      g_occluded = false;
      if (g_resize_w != 0 && g_resize_h != 0) {
        CleanupRenderTarget();
        g_swap_chain->ResizeBuffers(0, g_resize_w, g_resize_h, DXGI_FORMAT_UNKNOWN, 0);
        g_resize_w = g_resize_h = 0;
        CreateRenderTarget();
      }

      ImGui_ImplDX11_NewFrame();
      ImGui_ImplWin32_NewFrame();
      app.BeforeNewFrame();  // self-test input injection (after the backend's own mouse events)
      ImGui::NewFrame();
      bool quit = false;
      app.Frame(quit);
      if (quit)
        done = true;  // window is destroyed after the loop
      ImGui::Render();
      g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
      g_context->ClearRenderTargetView(g_rtv, clear);
      ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
      HRESULT hr = g_swap_chain->Present(1, 0);
      g_occluded = (hr == DXGI_STATUS_OCCLUDED);
    }
  }  // App destructor: saves settings, stops RTSP sessions, waits for worker jobs

  ImGui_ImplDX11_Shutdown();
  ImGui_ImplWin32_Shutdown();
  ImGui::DestroyContext();
  CleanupDeviceD3D();
  if (::IsWindow(hwnd))
    ::DestroyWindow(hwnd);
  ::UnregisterClassW(wc.lpszClassName, instance);
  return 0;
}
