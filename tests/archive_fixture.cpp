#include "archive_fixture.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstring>
#include <ctime>
#include <fstream>

#include "archive_define.h"
#include "tester/time_util.h"

namespace testfx {

namespace fs = std::filesystem;

namespace {

void Put(std::vector<char>& buf, const void* p, size_t n) {
  const char* c = static_cast<const char*>(p);
  buf.insert(buf.end(), c, c + n);
}

std::tm Gm(uint64_t ms) {
  const std::time_t s = static_cast<std::time_t>(ms / 1000);
  std::tm tm{};
  gmtime_s(&tm, &s);
  return tm;
}

// One chunk: [int header_size][int count]([int type][header])... payloads...
std::vector<char> BuildChunk(const Gop& g, uint64_t& begin, uint64_t& end) {
  struct Item {
    ArchiveType type;
    VideoHeader video{};
    MetaHeader meta{};
    std::vector<char> payload;
  };
  std::vector<Item> items;
  for (int i = 0; i < g.frames; ++i) {
    const uint64_t ts = g.start_ms + static_cast<uint64_t>(i) * g.interval_ms;
    Item v;
    v.type = kArchiveTypeFrameVideo;
    v.payload.resize(16, 0);
    std::memcpy(v.payload.data(), &ts, sizeof(ts));
    v.video.packet_size = static_cast<unsigned int>(v.payload.size());
    v.video.codecType = Pnx::Media::VideoCodecType::H264;
    v.video.packet_timestamp_msec = ts;
    v.video.width = 1920;
    v.video.height = 1080;
    v.video.frameType = i == 0 ? Pnx::Media::VideoFrameType::I_FRAME : Pnx::Media::VideoFrameType::P_FRAME;
    v.video.fps = 1000.0f / static_cast<float>(g.interval_ms);
    items.push_back(v);
    Item m;
    m.type = kArchiveTypeMeta;
    const std::string text = "<meta ts=\"" + std::to_string(ts) + "\"/>";
    m.payload.assign(text.begin(), text.end());
    m.meta.packet_size = static_cast<unsigned int>(m.payload.size());
    m.meta.packet_timestamp_msec = ts + 5;
    items.push_back(m);
    begin = i == 0 ? ts : begin;
    end = ts;
  }
  int header_size = static_cast<int>(sizeof(int) * 2);
  for (const auto& it : items)
    header_size += static_cast<int>(sizeof(int) + (it.type == kArchiveTypeFrameVideo ? sizeof(VideoHeader) : sizeof(MetaHeader)));
  std::vector<char> chunk;
  const int count = static_cast<int>(items.size());
  Put(chunk, &header_size, sizeof(int));
  Put(chunk, &count, sizeof(int));
  for (const auto& it : items) {
    const int type = it.type;
    Put(chunk, &type, sizeof(int));
    if (it.type == kArchiveTypeFrameVideo)
      Put(chunk, &it.video, sizeof(VideoHeader));
    else
      Put(chunk, &it.meta, sizeof(MetaHeader));
  }
  for (const auto& it : items)
    Put(chunk, it.payload.data(), it.payload.size());
  return chunk;
}

}  // namespace

std::vector<uint64_t> FrameTimes(const std::vector<Gop>& gops) {
  std::vector<uint64_t> out;
  for (const auto& g : gops)
    for (int i = 0; i < g.frames; ++i)
      out.push_back(g.start_ms + static_cast<uint64_t>(i) * g.interval_ms);
  return out;
}

uint64_t Utc(const char* text) {
  auto t = tester::ParseTime(std::string(text) + "Z");
  EXPECT_TRUE(t.has_value()) << text;
  return t.value_or(0);
}

ArchiveFixture::ArchiveFixture(const std::string& name) {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  root_ = fs::temp_directory_path() / ("bat_fixture_" + name + "_" + std::to_string(stamp));
  fs::create_directories(root_);
  channel_ = "fixture-" + name;
}

ArchiveFixture::~ArchiveFixture() {
  std::error_code ec;
  fs::remove_all(root_, ec);
}

std::string ArchiveFixture::DrivePath(const std::string& drive) const { return (root_ / ("drive" + drive)).string(); }

tester::ReaderConfig ArchiveFixture::Config(const std::vector<std::string>& drives) const {
  tester::ReaderConfig c;
  c.base_directory = "arch";  // relative: joined to each drive path
  for (const auto& d : drives)
    c.drives.push_back(DrivePath(d));
  c.channel_id = channel_;
  c.profile = 1;
  return c;
}

fs::path ArchiveFixture::AddFile(const std::string& drive, const std::vector<Gop>& gops, const std::string& profile, bool exact_eof) {
  EXPECT_FALSE(gops.empty());
  const uint64_t first = gops.front().start_ms;
  const std::tm tm = Gm(first);
  char folder[32], file[64];
  std::snprintf(folder, sizeof(folder), "%04d/%02d/%02d/%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour);
  std::snprintf(file, sizeof(file), "%04d%02d%02d%02d%02d%02d%03d_%s.dat", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min,
                tm.tm_sec, static_cast<int>(first % 1000), profile.c_str());
  const fs::path dir = fs::path(DrivePath(drive)) / "arch" / channel_ / folder;
  fs::create_directories(dir);

  // Index block (g_dio_indexer_size_ bytes): "PFFT", version, ArchiveIndexHeader entries.
  std::vector<char> index(static_cast<size_t>(g_dio_indexer_size_), 0);
  std::memcpy(index.data(), "PFFT", 4);
  const uint16_t version = 1;
  std::memcpy(index.data() + 4, &version, 2);
  std::vector<char> data;
  size_t entry_pos = 6;
  for (const auto& g : gops) {
    uint64_t begin = 0, end = 0;
    std::vector<char> chunk = BuildChunk(g, begin, end);
    ArchiveIndexHeader h;
    h.type = kArchiveTypeGopVideo;
    h.file_offset = g_dio_indexer_size_ + static_cast<int>(data.size());
    // Like the recorder (ArchiveChunkBuffer::GetChunkTotalSize): the entry's size is 4 bytes more
    // than the chunk, and the next chunk starts after them.
    chunk.resize(chunk.size() + 4, 0);
    h.packet_size = static_cast<int>(chunk.size());
    h.encryption_type = kEncryptionNone;
    h.begin_timestamp_msec = begin;
    h.end_timestamp_msec = end;
    std::memcpy(index.data() + entry_pos, &h, sizeof(h));
    entry_pos += sizeof(h);
    data.insert(data.end(), chunk.begin(), chunk.end());
  }
  if (!exact_eof)
    data.resize(data.size() + 4096, 0);  // the writer leaves the rest of the last page / buffer

  const fs::path path = dir / file;
  std::ofstream out(path, std::ios::binary);
  out.write(index.data(), static_cast<std::streamsize>(index.size()));
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
  EXPECT_TRUE(out.good()) << path.string();
  return path;
}

}  // namespace testfx
