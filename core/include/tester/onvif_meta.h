#pragma once
// Extracts object bounding boxes from ONVIF analytics metadata (tt:MetadataStream XML) for the
// playback overlay. Tolerant: unknown tags are ignored, namespace prefixes do not matter.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace tester {

struct MetaBox {
  // Normalized to the picture: 0..1, origin top-left.
  float left = 0, top = 0, right = 0, bottom = 0;
  std::string object_id;
  std::string type;         // tt:Class/tt:Type text, e.g. "Human"
  float likelihood = -1.0f;  // -1 when absent
};

struct MetaFrame {
  uint64_t timestamp_ms = 0;
  std::vector<MetaBox> boxes;
};

// ONVIF coordinates go through the frame's tt:Transformation (Translate/Scale) into [-1, 1]
// (y up); without a Transformation they are taken as already normalized to [-1, 1].
std::vector<MetaBox> ParseOnvifBoxes(std::string_view xml);

}  // namespace tester
