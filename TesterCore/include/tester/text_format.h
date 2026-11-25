#pragma once
// Pretty-printing for metadata payloads (ONVIF XML, JSON). Tolerant of malformed input:
// it never throws and always returns something readable.

#include <string>
#include <string_view>

namespace tester {

enum class TextKind { Plain, Xml, Json };

const char* TextKindName(TextKind kind);
TextKind DetectTextKind(std::string_view text);

// Re-indents XML/JSON with one tab per level and one element per line.
// Plain text is returned unchanged. `kind` receives the detected type.
std::string PrettyFormat(std::string_view text, TextKind* kind = nullptr);

std::string PrettyXml(std::string_view xml);
std::string PrettyJson(std::string_view json);

}  // namespace tester
