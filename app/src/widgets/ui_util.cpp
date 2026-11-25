#include "widgets/ui_util.h"

#include <Windows.h>
#include <commdlg.h>

#include "tester/time_util.h"

namespace ui {

void HelpMarker(const char* text) {
  ImGui::SameLine();
  ImGui::TextDisabled("(?)");
  if (ImGui::BeginItemTooltip()) {
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
  }
}

std::optional<uint64_t> TimeInput(const char* label, std::string& text, float width, bool* editing) {
  ImGui::SetNextItemWidth(width);
  ImGui::InputTextWithHint(label, "epoch ms or YYYY-MM-DD HH:MM:SS[.mmm][Z]", &text);
  if (editing)
    *editing = ImGui::IsItemActive();
  auto value = tester::ParseTime(text);
  ImGui::SameLine();
  if (value) {
    ImGui::TextColored(ColorDim(), "= %llu | UTC %s | Local %s", static_cast<unsigned long long>(*value), tester::FormatUtc(*value).c_str(),
                       tester::FormatLocal(*value).c_str());
  } else if (!text.empty()) {
    ImGui::TextColored(ColorError(), "invalid time");
  } else {
    ImGui::TextDisabled("(empty)");
  }
  return value;
}

namespace {

std::string RunDialog(bool save, const wchar_t* filter, const wchar_t* default_ext, const std::string& initial_dir) {
  wchar_t file[MAX_PATH * 4] = {};
  std::wstring dir = tester::Utf8ToWide(initial_dir);
  OPENFILENAMEW ofn = {};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = GetActiveWindow();
  ofn.lpstrFilter = filter;
  ofn.lpstrFile = file;
  ofn.nMaxFile = static_cast<DWORD>(std::size(file));
  ofn.lpstrInitialDir = dir.empty() ? nullptr : dir.c_str();
  ofn.lpstrDefExt = default_ext;
  ofn.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : (OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST));
  BOOL ok = save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
  return ok ? tester::WideToUtf8(file) : std::string();
}

}  // namespace

std::string OpenFileDialog(const wchar_t* filter, const std::string& initial_dir) { return RunDialog(false, filter, nullptr, initial_dir); }

std::string SaveFileDialog(const wchar_t* filter, const wchar_t* default_ext, const std::string& initial_dir) {
  return RunDialog(true, filter, default_ext, initial_dir);
}

void StatusText(bool ok, const std::string& text) { ImGui::TextColored(ok ? ColorOk() : ColorError(), "%s", text.c_str()); }

}  // namespace ui
