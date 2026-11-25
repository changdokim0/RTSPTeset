#pragma once
#include <cstdint>
#include <optional>
#include <string>

#include "imgui.h"
#include "misc/cpp/imgui_stdlib.h"

namespace ui {

// "(?)" marker with a tooltip.
void HelpMarker(const char* text);

// Time text box (epoch ms / seconds / "YYYY-MM-DD HH:MM:SS[.mmm][Z]") with a parsed preview line.
// Returns the parsed value (nullopt when invalid or empty).
// `editing` (optional) receives whether the text field is being edited.
std::optional<uint64_t> TimeInput(const char* label, std::string& text, float width = 260.0f, bool* editing = nullptr);

// Native file dialogs; return UTF-8 path or empty when cancelled.
std::string OpenFileDialog(const wchar_t* filter, const std::string& initial_dir);
std::string SaveFileDialog(const wchar_t* filter, const wchar_t* default_ext, const std::string& initial_dir);

// Colored status text.
void StatusText(bool ok, const std::string& text);

inline ImVec4 ColorOk() { return ImVec4(0.45f, 0.85f, 0.45f, 1.0f); }
inline ImVec4 ColorWarn() { return ImVec4(0.95f, 0.75f, 0.30f, 1.0f); }
inline ImVec4 ColorError() { return ImVec4(0.95f, 0.40f, 0.40f, 1.0f); }
inline ImVec4 ColorDim() { return ImVec4(0.60f, 0.60f, 0.60f, 1.0f); }

// Disables the following widgets while `disabled` is true (RAII).
class DisabledScope {
 public:
  explicit DisabledScope(bool disabled) { ImGui::BeginDisabled(disabled); }
  ~DisabledScope() { ImGui::EndDisabled(); }
};

}  // namespace ui
