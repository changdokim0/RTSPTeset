#pragma once
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "tester/frame_record.h"

namespace testutil {

inline tester::FrameRecord Video(uint64_t ts, bool key, uint16_t w = 1920, uint16_t h = 1080,
                                 Pnx::Media::VideoCodecType codec = Pnx::Media::VideoCodecType::H264, uint32_t size = 1000) {
  tester::FrameRecord r;
  r.kind = tester::RecordKind::Video;
  r.frame_type = key ? Pnx::Media::VideoFrameType::I_FRAME : Pnx::Media::VideoFrameType::P_FRAME;
  r.codec = codec;
  r.width = w;
  r.height = h;
  r.timestamp_ms = ts;
  r.packet_size = size;
  return r;
}

inline tester::FrameRecord Other(tester::RecordKind kind, uint64_t ts, uint32_t size = 100) {
  tester::FrameRecord r;
  r.kind = kind;
  r.timestamp_ms = ts;
  r.packet_size = size;
  return r;
}

inline std::vector<tester::FrameRecord> Indexed(std::vector<tester::FrameRecord> v) {
  for (size_t i = 0; i < v.size(); ++i)
    v[i].index = i;
  return v;
}

inline std::string Env(const char* name) {
  char* value = nullptr;
  size_t len = 0;
  if (_dupenv_s(&value, &len, name) != 0 || value == nullptr)
    return {};
  std::string s(value);
  free(value);
  return s;
}

}  // namespace testutil
