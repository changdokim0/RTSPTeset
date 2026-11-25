#include "tester/text_format.h"

#include <cctype>
#include <vector>

namespace tester {

namespace {

bool IsSpace(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }

std::string_view Trim(std::string_view s) {
  while (!s.empty() && IsSpace(s.front()))
    s.remove_prefix(1);
  while (!s.empty() && IsSpace(s.back()))
    s.remove_suffix(1);
  return s;
}

bool StartsWith(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

void AppendLine(std::string& out, int depth, std::string_view text) {
  if (!out.empty())
    out.push_back('\n');
  out.append(static_cast<size_t>(depth < 0 ? 0 : depth), '\t');
  out.append(text);
}

// ---- XML ----
enum class XmlTok { Open, Close, SelfClose, Special, Text };

struct XmlToken {
  XmlTok type;
  std::string_view text;
  std::string_view name;  // tag name for Open/Close
};

std::string_view TagName(std::string_view tag) {
  size_t b = (tag.size() > 1 && tag[1] == '/') ? 2 : 1;
  size_t e = b;
  while (e < tag.size() && !IsSpace(tag[e]) && tag[e] != '>' && tag[e] != '/')
    ++e;
  return tag.substr(b, e - b);
}

std::vector<XmlToken> TokenizeXml(std::string_view s) {
  std::vector<XmlToken> toks;
  size_t i = 0;
  while (i < s.size()) {
    if (s[i] != '<') {
      size_t e = s.find('<', i);
      if (e == std::string_view::npos)
        e = s.size();
      std::string_view t = Trim(s.substr(i, e - i));
      if (!t.empty())
        toks.push_back({XmlTok::Text, t, {}});
      i = e;
      continue;
    }
    std::string_view rest = s.substr(i);
    size_t end;
    XmlTok type;
    if (StartsWith(rest, "<!--")) {
      end = s.find("-->", i + 4);
      end = end == std::string_view::npos ? s.size() : end + 3;
      type = XmlTok::Special;
    } else if (StartsWith(rest, "<![CDATA[")) {
      end = s.find("]]>", i + 9);
      end = end == std::string_view::npos ? s.size() : end + 3;
      type = XmlTok::Text;
    } else {
      // Find the closing '>' outside quoted attribute values.
      char quote = 0;
      end = i + 1;
      while (end < s.size()) {
        char c = s[end];
        if (quote) {
          if (c == quote)
            quote = 0;
        } else if (c == '"' || c == '\'') {
          quote = c;
        } else if (c == '>') {
          break;
        }
        ++end;
      }
      end = end < s.size() ? end + 1 : s.size();
      std::string_view tag = s.substr(i, end - i);
      if (StartsWith(tag, "<?") || StartsWith(tag, "<!"))
        type = XmlTok::Special;
      else if (StartsWith(tag, "</"))
        type = XmlTok::Close;
      else if (tag.size() >= 2 && tag[tag.size() - 2] == '/')
        type = XmlTok::SelfClose;
      else
        type = XmlTok::Open;
    }
    std::string_view tag = s.substr(i, end - i);
    toks.push_back({type, tag, (type == XmlTok::Open || type == XmlTok::Close) ? TagName(tag) : std::string_view{}});
    i = end;
  }
  return toks;
}

}  // namespace

const char* TextKindName(TextKind kind) {
  switch (kind) {
    case TextKind::Xml: return "XML";
    case TextKind::Json: return "JSON";
    default: return "Text";
  }
}

TextKind DetectTextKind(std::string_view text) {
  std::string_view t = Trim(text);
  if (StartsWith(t, "\xEF\xBB\xBF"))  // UTF-8 BOM
    t = Trim(t.substr(3));
  if (t.empty())
    return TextKind::Plain;
  if (t.front() == '<' && t.back() == '>')
    return TextKind::Xml;
  if ((t.front() == '{' && t.back() == '}') || (t.front() == '[' && t.back() == ']'))
    return TextKind::Json;
  return TextKind::Plain;
}

std::string PrettyXml(std::string_view xml) {
  const auto toks = TokenizeXml(xml);
  std::string out;
  out.reserve(xml.size() + xml.size() / 4);
  int depth = 0;
  for (size_t i = 0; i < toks.size(); ++i) {
    const auto& t = toks[i];
    switch (t.type) {
      case XmlTok::Open:
        // <a>text</a> and <a></a> stay on one line.
        if (i + 2 < toks.size() && toks[i + 1].type == XmlTok::Text && toks[i + 2].type == XmlTok::Close && toks[i + 2].name == t.name) {
          AppendLine(out, depth, std::string(t.text) + std::string(toks[i + 1].text) + std::string(toks[i + 2].text));
          i += 2;
        } else if (i + 1 < toks.size() && toks[i + 1].type == XmlTok::Close && toks[i + 1].name == t.name) {
          AppendLine(out, depth, std::string(t.text) + std::string(toks[i + 1].text));
          i += 1;
        } else {
          AppendLine(out, depth, t.text);
          ++depth;
        }
        break;
      case XmlTok::Close:
        depth = depth > 0 ? depth - 1 : 0;
        AppendLine(out, depth, t.text);
        break;
      default:
        AppendLine(out, depth, t.text);
        break;
    }
  }
  return out;
}

std::string PrettyJson(std::string_view json) {
  std::string out;
  out.reserve(json.size() + json.size() / 4);
  int depth = 0;
  auto newline = [&]() {
    out.push_back('\n');
    out.append(static_cast<size_t>(depth < 0 ? 0 : depth), '\t');
  };
  bool in_string = false;
  for (size_t i = 0; i < json.size(); ++i) {
    const char c = json[i];
    if (in_string) {
      out.push_back(c);
      if (c == '\\' && i + 1 < json.size())
        out.push_back(json[++i]);
      else if (c == '"')
        in_string = false;
      continue;
    }
    if (IsSpace(c))
      continue;
    switch (c) {
      case '"':
        in_string = true;
        out.push_back(c);
        break;
      case '{':
      case '[': {
        out.push_back(c);
        // keep empty containers compact: {} []
        size_t j = i + 1;
        while (j < json.size() && IsSpace(json[j]))
          ++j;
        if (j < json.size() && (json[j] == '}' || json[j] == ']')) {
          out.push_back(json[j]);
          i = j;
        } else {
          ++depth;
          newline();
        }
        break;
      }
      case '}':
      case ']':
        --depth;
        newline();
        out.push_back(c);
        break;
      case ',':
        out.push_back(c);
        newline();
        break;
      case ':':
        out += ": ";
        break;
      default:
        out.push_back(c);
        break;
    }
  }
  return out;
}

std::string PrettyFormat(std::string_view text, TextKind* kind) {
  const TextKind k = DetectTextKind(text);
  if (kind)
    *kind = k;
  switch (k) {
    case TextKind::Xml: return PrettyXml(text);
    case TextKind::Json: return PrettyJson(text);
    default: return std::string(text);
  }
}

}  // namespace tester
