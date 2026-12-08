#include "tester/frame_record.h"

#include <cstdio>
#include <sstream>

#include "archive_object.h"
#include "tester/time_util.h"

namespace tester {

using Pnx::Media::VideoCodecType;
using Pnx::Media::VideoFrameType;

const char* KindName(RecordKind kind) {
  switch (kind) {
    case RecordKind::Video: return "Video";
    case RecordKind::Audio: return "Audio";
    case RecordKind::Meta: return "Meta";
    default: return "Other";
  }
}

const char* CodecName(VideoCodecType codec) {
  switch (codec) {
    case VideoCodecType::H265: return "H265";
    case VideoCodecType::H264: return "H264";
    case VideoCodecType::MJPEG: return "MJPEG";
    case VideoCodecType::MPEG4: return "MPEG4";
    case VideoCodecType::VP8: return "VP8";
    case VideoCodecType::VP9: return "VP9";
    case VideoCodecType::AV1: return "AV1";
    case VideoCodecType::GIF: return "GIF";
    default: return "Unknown";
  }
}

const char* FrameTypeName(VideoFrameType type) {
  switch (type) {
    case VideoFrameType::I_FRAME: return "I";
    case VideoFrameType::P_FRAME: return "P";
    default: return "?";
  }
}

FrameRecord MakeRecord(const std::shared_ptr<StreamBuffer>& buffer, size_t index, size_t group_index) {
  FrameRecord r;
  r.index = index;
  r.group_index = group_index;
  r.buffer = buffer;
  if (!buffer)
    return r;

  r.archive_type = static_cast<int>(buffer->archive_type);
  r.packet_size = buffer->packet_size;
  r.timestamp_ms = buffer->timestamp_msec;

  if (auto video = std::dynamic_pointer_cast<VideoData>(buffer)) {
    r.kind = RecordKind::Video;
    r.codec = video->archive_header.codecType;
    r.frame_type = video->archive_header.frameType;
    r.width = video->archive_header.width;
    r.height = video->archive_header.height;
  } else if (std::dynamic_pointer_cast<AudioData>(buffer)) {
    r.kind = RecordKind::Audio;
  } else if (std::dynamic_pointer_cast<MetaData>(buffer)) {
    r.kind = RecordKind::Meta;
  } else {
    switch (buffer->archive_type) {
      case kArchiveTypeFrameVideo:
      case kArchiveTypeGopVideo: r.kind = RecordKind::Video; break;
      case kArchiveTypeAudio: r.kind = RecordKind::Audio; break;
      case kArchiveTypeMeta: r.kind = RecordKind::Meta; break;
      default: r.kind = RecordKind::Other; break;
    }
  }
  return r;
}

void AppendRecords(const std::vector<std::shared_ptr<StreamBuffer>>& buffers, size_t group_index, std::vector<FrameRecord>& out) {
  for (const auto& b : buffers)
    out.push_back(MakeRecord(b, out.size(), group_index));
}

const uint8_t* PayloadData(const FrameRecord& record) {
  if (record.bytes)
    return record.bytes->data();
  if (!record.buffer || !record.buffer->buffer)
    return nullptr;
  return record.buffer->buffer->data();
}

size_t PayloadSize(const FrameRecord& record) {
  if (record.bytes)
    return record.bytes->size();
  if (!record.buffer || !record.buffer->buffer)
    return 0;
  return record.buffer->buffer->dataSize();
}

std::string PayloadText(const FrameRecord& record, size_t max_bytes) {
  const uint8_t* data = PayloadData(record);
  size_t size = std::min(PayloadSize(record), max_bytes);
  std::string text;
  text.reserve(size);
  for (size_t i = 0; i < size; ++i) {
    unsigned char c = data[i];
    if (c == 0)
      break;
    text.push_back((c >= 0x20 || c == '\n' || c == '\r' || c == '\t' || c >= 0x80) ? static_cast<char>(c) : '.');
  }
  return text;
}

std::string HexDump(const uint8_t* data, size_t size, size_t max_bytes) {
  if (!data || size == 0)
    return {};
  size_t n = std::min(size, max_bytes);
  std::string out;
  char line[128];
  for (size_t off = 0; off < n; off += 16) {
    int pos = std::snprintf(line, sizeof(line), "%08zx  ", off);
    for (size_t i = 0; i < 16; ++i) {
      if (off + i < n)
        pos += std::snprintf(line + pos, sizeof(line) - pos, "%02x ", data[off + i]);
      else
        pos += std::snprintf(line + pos, sizeof(line) - pos, "   ");
    }
    pos += std::snprintf(line + pos, sizeof(line) - pos, " ");
    for (size_t i = 0; i < 16 && off + i < n; ++i) {
      unsigned char c = data[off + i];
      line[pos++] = (c >= 0x20 && c < 0x7f) ? static_cast<char>(c) : '.';
    }
    line[pos++] = '\n';
    out.append(line, pos);
  }
  if (n < size)
    out += "... (" + std::to_string(size - n) + " more bytes)\n";
  return out;
}

std::string ToTsvHeader() {
  return "Index\tGroup\tType\tCodec\tFrame\tResolution\tPacketSize\tEpochMs\tDeltaMs\tUTC\tLocal";
}

std::string ToTsvRow(const FrameRecord& r, int64_t delta_ms) {
  std::ostringstream os;
  os << r.index << '\t' << r.group_index << '\t' << KindName(r.kind) << '\t';
  if (r.IsVideo())
    os << CodecName(r.codec) << '\t' << FrameTypeName(r.frame_type) << '\t' << r.width << 'x' << r.height;
  else
    os << "\t\t";
  os << '\t' << r.packet_size << '\t' << r.timestamp_ms << '\t' << delta_ms << '\t' << FormatUtc(r.timestamp_ms) << '\t'
     << FormatLocal(r.timestamp_ms);
  return os.str();
}

}  // namespace tester
