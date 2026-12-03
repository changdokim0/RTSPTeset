#pragma once
// Synthetic archive for archive_manager read-path tests.
//
// Writes .dat files in the on-disk format the reader parses (FileIndexer::ParseMainHeader,
// DataLoader::LoadData, ReaderStreamChunk::LoadFrames) into a temporary folder:
//   <root>/<drive>/<base>/<channel>/YYYY/MM/DD/HH/<yyyymmddHHMMSSmmm>_<profile>.dat
// so recordings with gaps, one-frame files, several files per hour and several drives can be
// built exactly, independent of real archive data (which is rotated away over time).
//
// Each GOP is written as one index entry (kArchiveTypeGopVideo) holding its video frames, every
// video frame followed by one metadata item (like real recordings). The video payload is 16 bytes
// starting with the frame timestamp, so tests can check which frame they received.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "tester/archive_reader_session.h"

namespace testfx {

struct Gop {
  uint64_t start_ms = 0;  // timestamp of the I-frame
  int frames = 1;         // I-frame + (frames - 1) P-frames
  int interval_ms = 100;  // between frames (10 fps)
};

// Frames of `gops` as timestamps, in order.
std::vector<uint64_t> FrameTimes(const std::vector<Gop>& gops);

class ArchiveFixture {
 public:
  // `name` makes the temp folder and the channel id unique per test.
  explicit ArchiveFixture(const std::string& name);
  ~ArchiveFixture();
  ArchiveFixture(const ArchiveFixture&) = delete;
  ArchiveFixture& operator=(const ArchiveFixture&) = delete;

  // One file on `drive` ("A", "B", ...) holding `gops`. The file name is the first frame's time.
  // `exact_eof`: the last chunk ends exactly at the end of the file (no trailing bytes).
  std::filesystem::path AddFile(const std::string& drive, const std::vector<Gop>& gops, const std::string& profile = "primary",
                                bool exact_eof = false);

  // Reader configuration for these drives (base directory and channel of this fixture).
  tester::ReaderConfig Config(const std::vector<std::string>& drives = {"A"}) const;
  std::string DrivePath(const std::string& drive) const;
  const std::string& Channel() const { return channel_; }

 private:
  std::filesystem::path root_;
  std::string channel_;
};

// "2026-11-26 01:40:01.166" UTC -> epoch ms (test convenience; aborts the test on bad input).
uint64_t Utc(const char* text);

}  // namespace testfx
