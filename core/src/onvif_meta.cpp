#include "tester/onvif_meta.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>

namespace tester {

namespace {

struct Tag {
  std::string name;  // local name (namespace prefix removed)
  bool closing = false;
  bool self_closing = false;
  std::map<std::string, std::string> attrs;
};

std::string LocalName(std::string_view n) {
  size_t colon = n.rfind(':');
  return std::string(colon == std::string_view::npos ? n : n.substr(colon + 1));
}

// Parses "<name a="1" b='2'>" / "</name>" / "<name/>".
Tag ParseTag(std::string_view t) {
  Tag tag;
  size_t i = 1;
  if (i < t.size() && t[i] == '/') {
    tag.closing = true;
    ++i;
  }
  size_t name_end = i;
  while (name_end < t.size() && !std::isspace(static_cast<unsigned char>(t[name_end])) && t[name_end] != '>' && t[name_end] != '/')
    ++name_end;
  tag.name = LocalName(t.substr(i, name_end - i));
  tag.self_closing = t.size() >= 2 && t[t.size() - 2] == '/';
  size_t p = name_end;
  while (p < t.size()) {
    while (p < t.size() && (std::isspace(static_cast<unsigned char>(t[p])) || t[p] == '/' || t[p] == '>'))
      ++p;
    size_t eq = t.find('=', p);
    if (eq == std::string_view::npos)
      break;
    std::string key = LocalName(std::string_view(t.substr(p, eq - p)));
    key.erase(std::remove_if(key.begin(), key.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)); }), key.end());
    size_t q = eq + 1;
    while (q < t.size() && std::isspace(static_cast<unsigned char>(t[q])))
      ++q;
    if (q >= t.size() || (t[q] != '"' && t[q] != '\''))
      break;
    const char quote = t[q];
    size_t end = t.find(quote, q + 1);
    if (end == std::string_view::npos)
      break;
    tag.attrs[key] = std::string(t.substr(q + 1, end - q - 1));
    p = end + 1;
  }
  return tag;
}

float Attr(const Tag& t, const char* key, float def) {
  auto it = t.attrs.find(key);
  if (it == t.attrs.end())
    return def;
  char* end = nullptr;
  float v = std::strtof(it->second.c_str(), &end);
  return end != it->second.c_str() ? v : def;
}

}  // namespace

std::vector<MetaBox> ParseOnvifBoxes(std::string_view xml, std::string* source) {
  if (source)
    source->clear();
  struct RawBox {
    MetaBox box;
    float l = 0, t = 0, r = 0, b = 0;
    bool has_bbox = false;
  };
  float tx = 0, ty = 0, sx = 1, sy = 1;  // tt:Transformation (identity: already in [-1, 1])
  std::vector<RawBox> raw;
  long current_idx = -1;  // index into raw (a pointer would dangle when raw grows)
  auto cur = [&]() -> RawBox* { return current_idx >= 0 ? &raw[static_cast<size_t>(current_idx)] : nullptr; };
  bool in_type = false;

  size_t i = 0;
  while (i < xml.size()) {
    if (xml[i] != '<') {
      size_t e = xml.find('<', i);
      if (e == std::string_view::npos)
        e = xml.size();
      if (in_type && cur()) {
        std::string text(xml.substr(i, e - i));
        size_t b = text.find_first_not_of(" \t\r\n"), en = text.find_last_not_of(" \t\r\n");
        if (b != std::string::npos)
          cur()->box.type = text.substr(b, en - b + 1);
      }
      i = e;
      continue;
    }
    size_t end = xml.find('>', i);
    if (end == std::string_view::npos)
      break;
    std::string_view raw_tag = xml.substr(i, end - i + 1);
    i = end + 1;
    if (raw_tag.size() > 1 && (raw_tag[1] == '?' || raw_tag[1] == '!'))
      continue;
    Tag tag = ParseTag(raw_tag);
    if (tag.name == "MotionSource" && !tag.closing && source) {
      auto it = tag.attrs.find("type");
      *source = it != tag.attrs.end() && !it->second.empty() ? it->second : "motion";
    } else if (tag.name == "Translate" && !tag.closing) {
      tx = Attr(tag, "x", tx);
      ty = Attr(tag, "y", ty);
    } else if (tag.name == "Scale" && !tag.closing) {
      sx = Attr(tag, "x", sx);
      sy = Attr(tag, "y", sy);
    } else if (tag.name == "Object") {
      if (tag.closing) {
        current_idx = -1;
      } else if (!tag.self_closing) {
        raw.push_back({});
        current_idx = static_cast<long>(raw.size()) - 1;
        auto it = tag.attrs.find("ObjectId");
        if (it != tag.attrs.end())
          cur()->box.object_id = it->second;
      }
    } else if (tag.name == "BoundingBox" && cur() && !tag.closing) {
      cur()->l = Attr(tag, "left", 0);
      cur()->t = Attr(tag, "top", 0);
      cur()->r = Attr(tag, "right", 0);
      cur()->b = Attr(tag, "bottom", 0);
      cur()->has_bbox = true;
    } else if (tag.name == "Type" && cur()) {
      in_type = !tag.closing && !tag.self_closing;
      if (in_type)
        cur()->box.likelihood = Attr(tag, "Likelihood", -1.0f);
    }
  }

  std::vector<MetaBox> out;
  auto to_u = [&](float x) { return std::clamp((x * sx + tx + 1.0f) * 0.5f, 0.0f, 1.0f); };
  auto to_v = [&](float y) { return std::clamp((1.0f - (y * sy + ty)) * 0.5f, 0.0f, 1.0f); };
  for (auto& rb : raw) {
    if (!rb.has_bbox)
      continue;
    MetaBox b = rb.box;
    const float u0 = to_u(rb.l), u1 = to_u(rb.r), v0 = to_v(rb.t), v1 = to_v(rb.b);
    b.left = std::min(u0, u1);
    b.right = std::max(u0, u1);
    b.top = std::min(v0, v1);
    b.bottom = std::max(v0, v1);
    out.push_back(std::move(b));
  }
  return out;
}

}  // namespace tester
