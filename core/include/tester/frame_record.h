#pragma once
// Lightweight, UI-friendly view of one archive packet (video/audio/meta).
// The raw packet stays alive through `buffer`; everything else is a plain copy
// so the analysis code can be unit-tested without real archive data.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Pnx++/Media/MediaDefine.h"

class StreamBuffer;  // archive_manager/includes/archive_object.h

namespace tester {

enum class RecordKind { Video, Audio, Meta, Other };

struct FrameRecord {
  size_t index = 0;        // position in the owning list
  size_t group_index = 0;  // which GetNextData()/GetGop() call produced it
  int archive_type = 0;    // raw ArchiveType value
  RecordKind kind = RecordKind::Other;
  Pnx::Media::VideoCodecType codec = Pnx::Media::VideoCodecType::Unknown;
  Pnx::Media::VideoFrameType frame_type = Pnx::Media::VideoFrameType::Unknown;
  uint16_t width = 0;
  uint16_t height = 0;
  uint32_t packet_size = 0;
  uint64_t timestamp_ms = 0;
  std::shared_ptr<StreamBuffer> buffer;
  std::shared_ptr<const std::vector<uint8_t>> bytes;

  bool IsVideo() const { return kind == RecordKind::Video; }
  bool IsKeyFrame() const { return IsVideo() && frame_type == Pnx::Media::VideoFrameType::I_FRAME; }
};

const char* KindName(RecordKind kind);
const char* CodecName(Pnx::Media::VideoCodecType codec);
const char* FrameTypeName(Pnx::Media::VideoFrameType type);

// Conversion from archive_manager buffers (implemented in archive_records.cpp).
FrameRecord MakeRecord(const std::shared_ptr<StreamBuffer>& buffer, size_t index, size_t group_index);
void AppendRecords(const std::vector<std::shared_ptr<StreamBuffer>>& buffers, size_t group_index, std::vector<FrameRecord>& out);

// Raw payload access (empty when the record has no buffer).
const uint8_t* PayloadData(const FrameRecord& record);
size_t PayloadSize(const FrameRecord& record);
// Meta payload as text (non-printable bytes replaced).
std::string PayloadText(const FrameRecord& record, size_t max_bytes = 64 * 1024);
// Classic 16-bytes-per-line hex dump of the first `max_bytes`.
std::string HexDump(const uint8_t* data, size_t size, size_t max_bytes = 512);

// Tab separated row (same columns as the UI table) for clipboard / CSV export.
std::string ToTsvHeader();
std::string ToTsvRow(const FrameRecord& record, int64_t delta_ms);

}  // namespace tester
