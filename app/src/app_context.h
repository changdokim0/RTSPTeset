#pragma once
// State shared by every panel.

#include <d3d11.h>

#include <filesystem>
#include <memory>

#include "tester/log_buffer.h"
#include "tester/settings.h"
#include "widgets/frame_preview.h"
#include "widgets/live_view.h"
#include "widgets/playback_view.h"

struct AppContext {
  ID3D11Device* device = nullptr;
  ID3D11DeviceContext* context = nullptr;  // immediate context (UI thread only)
  tester::Settings settings;
  std::filesystem::path settings_path;
  std::shared_ptr<tester::LogBuffer> log;
  PlaybackView playback;  // timeline / player for the Archive Reader channel (drawn inside the preview)
  LiveView live;          // live picture of an RTSP session (drawn inside the preview)
  FramePreview preview;   // single preview window fed by whichever panel selected a frame

  void SaveSettings() const { settings.Save(settings_path); }
};

// A test panel draws one or more ImGui windows. Add a new test by implementing this
// interface and registering it in App::App().
class Panel {
 public:
  virtual ~Panel() = default;
  virtual const char* Name() const = 0;  // menu label (View menu)
  virtual void Draw(AppContext& ctx) = 0;
  bool visible = true;
};
