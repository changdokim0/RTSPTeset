#include "tester/onvif_meta.h"

#include <algorithm>
#include <charconv>

namespace tester {

namespace {

// The parser runs for every metadata packet during playback (up to hundreds per second at high
// speed, 60 KB each with 128 objects), so it works on string_views and never allocates per tag.

constexpr bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::string_view LocalName(std::string_view n) {
  const size_t colon = n.rfind(':');
  return colon == std::string_view::npos ? n : n.substr(colon + 1);
}

struct TagView {
  std::string_view name;   // local name (namespace prefix removed)
  std::string_view attrs;  // text after the name
  bool closing = false;
  bool self_closing = false;
};

// t = "<name a="1" b='2'>" / "</name>" / "<name/>"
TagView ParseTag(std::string_view t) {
  TagView tag;
  size_t i = 1;
  if (i < t.size() && t[i] == '/') {
    tag.closing = true;
    ++i;
  }
  size_t end = i;
  while (end < t.size() && !IsSpace(t[end]) && t[end] != '>' && t[end] != '/')
    ++end;
  tag.name = LocalName(t.substr(i, end - i));
  tag.attrs = t.substr(end);
  tag.self_closing = t.size() >= 2 && t[t.size() - 2] == '/';
  return tag;
}

// Value of attribute `key` (namespace prefix of the attribute ignored), or nullopt.
bool FindAttr(std::string_view attrs, std::string_view key, std::string_view& value) {
  size_t p = 0;
  while ((p = attrs.find(key, p)) != std::string_view::npos) {
    const bool starts = p == 0 || IsSpace(attrs[p - 1]) || attrs[p - 1] == ':';
    size_t q = p + key.size();
    while (q < attrs.size() && IsSpace(attrs[q]))
      ++q;
    if (starts && q < attrs.size() && attrs[q] == '=') {
      ++q;
      while (q < attrs.size() && IsSpace(attrs[q]))
        ++q;
      if (q >= attrs.size() || (attrs[q] != '"' && attrs[q] != '\''))
        return false;
      const size_t close = attrs.find(attrs[q], q + 1);
      if (close == std::string_view::npos)
        return false;
      value = attrs.substr(q + 1, close - q - 1);
      return true;
    }
    p += key.size();
  }
  return false;
}

float AttrF(std::string_view attrs, std::string_view key, float def) {
  std::string_view v;
  if (!FindAttr(attrs, key, v))
    return def;
  while (!v.empty() && IsSpace(v.front()))
    v.remove_prefix(1);
  if (!v.empty() && v.front() == '+')
    v.remove_prefix(1);
  float out = def;
  const auto r = std::from_chars(v.data(), v.data() + v.size(), out);
  return r.ec == std::errc() ? out : def;
}

std::string_view Trim(std::string_view s) {
  while (!s.empty() && IsSpace(s.front()))
    s.remove_prefix(1);
  while (!s.empty() && IsSpace(s.back()))
    s.remove_suffix(1);
  return s;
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
        const std::string_view text = Trim(xml.substr(i, e - i));
        if (!text.empty())
          cur()->box.type.assign(text);
      }
      i = e;
      continue;
    }
    const size_t end = xml.find('>', i);
    if (end == std::string_view::npos)
      break;
    const std::string_view raw_tag = xml.substr(i, end - i + 1);
    i = end + 1;
    if (raw_tag.size() > 1 && (raw_tag[1] == '?' || raw_tag[1] == '!'))
      continue;
    const TagView tag = ParseTag(raw_tag);
    if (tag.name == "MotionSource" && !tag.closing && source) {
      std::string_view type;
      *source = FindAttr(tag.attrs, "type", type) && !type.empty() ? std::string(type) : std::string("motion");
    } else if (tag.name == "Translate" && !tag.closing) {
      tx = AttrF(tag.attrs, "x", tx);
      ty = AttrF(tag.attrs, "y", ty);
    } else if (tag.name == "Scale" && !tag.closing) {
      sx = AttrF(tag.attrs, "x", sx);
      sy = AttrF(tag.attrs, "y", sy);
    } else if (tag.name == "Object") {
      if (tag.closing) {
        current_idx = -1;
      } else if (!tag.self_closing) {
        raw.push_back({});
        current_idx = static_cast<long>(raw.size()) - 1;
        std::string_view id;
        if (FindAttr(tag.attrs, "ObjectId", id))
          cur()->box.object_id.assign(id);
      }
    } else if (tag.name == "BoundingBox" && cur() && !tag.closing) {
      cur()->l = AttrF(tag.attrs, "left", 0);
      cur()->t = AttrF(tag.attrs, "top", 0);
      cur()->r = AttrF(tag.attrs, "right", 0);
      cur()->b = AttrF(tag.attrs, "bottom", 0);
      cur()->has_bbox = true;
    } else if (tag.name == "Type" && cur()) {
      in_type = !tag.closing && !tag.self_closing;
      if (in_type)
        cur()->box.likelihood = AttrF(tag.attrs, "Likelihood", -1.0f);
    }
  }

  std::vector<MetaBox> out;
  out.reserve(raw.size());
  auto to_u = [&](float x) { return std::clamp((x * sx + tx + 1.0f) * 0.5f, 0.0f, 1.0f); };
  auto to_v = [&](float y) { return std::clamp((1.0f - (y * sy + ty)) * 0.5f, 0.0f, 1.0f); };
  for (auto& rb : raw) {
    if (!rb.has_bbox)
      continue;
    MetaBox b = std::move(rb.box);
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
