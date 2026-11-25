#pragma once
#include <d3d11.h>

#include <memory>
#include <vector>

#include "app_context.h"

class ArchiveFilePanel;

class App {
 public:
  App(ID3D11Device* device, ID3D11DeviceContext* context);
  ~App();
  // Draws one frame. Sets `quit` when the user chose File > Exit.
  void Frame(bool& quit);
  void BeforeNewFrame();

 private:
  void DrawMenu(bool& quit);
  void BuildDefaultLayout(unsigned int dockspace_id);

  AppContext ctx_;
  std::vector<std::unique_ptr<Panel>> panels_;
  ArchiveFilePanel* file_panel_ = nullptr;
  bool show_preview_ = true;
  bool show_about_ = false;
  bool reset_layout_ = false;
};
