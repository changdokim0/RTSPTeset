#pragma once
// Plays an archive channel through ArchiveManager on its own thread.
//
//   Forward : GetNextData one call at a time; every video packet goes once through a persistent
//             StreamDecoder (no re-decoding from the I-frame per frame).
//   Reverse : GetPrevData returns a whole GOP; the GOP is decoded in one pass and the pictures are
//             buffered and handed out newest-first.
//   Peek    : seek to a time and decode up to the frame at that time (used by the timeline).
//
// The player uses its own ReaderObjects, so it never moves the Archive Reader panel's reader.
// Decoded frames are queued for the UI, which paces them by timestamp and playback speed.
// All commands are asynchronous; results carry a generation so stale frames are discarded.

#include <d3d11.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "Pnx++/Media/MediaSourceFrame.h"
#include "tester/archive_reader_session.h"
#include "tester/onvif_meta.h"
#include "tester/stream_decoder.h"

class ReaderObject;

namespace tester {

struct TimelineRange {
  bool valid = false;
  uint64_t begin_ms = 0;
  uint64_t end_ms = 0;
  size_t drives_with_data = 0;
  std::string message;
};

struct PlayerFrame {
  uint64_t generation = 0;
  bool immediate = false;  // peek / step result: show at once, outside the playback clock
  YuvFramePtr frame;
};

struct PlayerStats {
  uint64_t next_calls = 0;
  uint64_t prev_calls = 0;
  uint64_t prev_fallbacks = 0;  // GetPrevData returned null too early; Seek + GetStreamGop used instead
  uint64_t frames_decoded = 0;
  double avg_next_ms = 0;    // ArchiveManager::GetNextData
  double avg_prev_ms = 0;    // ArchiveManager::GetPrevData
  double avg_decode_ms = 0;  // per decoded frame
  uint64_t skipped_until_key = 0;  // P-frames read before the first I-frame (not decodable)
  uint64_t ts_regressions = 0;     // forward playback: frame timestamp went backwards
  uint64_t gaps = 0;               // forward playback: > 1 s between frames
  size_t reverse_buffered = 0;
  size_t reverse_buffered_mb = 0;
  bool hardware = false;
  std::string fallback;  // why HW decoding was not used
  // Decoder time per decoded frame, split by step (ms).
  double avg_codec_ms = 0;     // send / receive
  double avg_transfer_ms = 0;  // HW surface -> CPU
  double avg_copy_ms = 0;      // into the YuvFrame
  uint64_t next_repeats = 0;  // GetNextData returned nothing newer (repeat / went back, archive_manager); sought past it
  uint64_t frames_not_output = 0;  // decoded at high speed but not copied out (never shown)
  uint64_t meta_packets = 0;
  double avg_meta_parse_ms = 0;  // ONVIF XML -> boxes, per metadata packet
  // Last seek / peek, split by step (ms).
  struct SeekTiming {
    double seek_gop = 0;     // Seek(Prev) + GetStreamGop for the GOP holding the target
    double decode = 0;       // decoding that GOP up to the target
    int decoded = 0;         // frames decoded for it
    double seek_next = 0;    // Seek(Next) for the forward reader
    double read_next = 0;    // GetNextData + decode until the frame after the target
    double total = 0;
  } last_seek;
};

enum class PlayState { Idle, Playing, Reverse, Ended };

class ArchivePlayer {
 public:
  ArchivePlayer();
  ~ArchivePlayer();
  ArchivePlayer(const ArchivePlayer&) = delete;
  ArchivePlayer& operator=(const ArchivePlayer&) = delete;

  // Applies a reader configuration and decode mode; stops playback when the configuration changed.
  void Configure(const ReaderConfig& cfg, DecodeMode mode, ID3D11Device* device);

  void RefreshTimeline();
  // Shows the frame at `time_ms` (nearest recording when there is none at that time).
  void Peek(uint64_t time_ms);
  // Timeline scrubbing: shows the I-frame of the GOP holding `time_ms` (one decode, no forward
  // read-ahead). A Peek at the release position makes it exact. Repeated calls replace each other.
  void Scrub(uint64_t time_ms);
  // `shown_ms` is the timestamp of the frame currently on screen (0 = none).
  void Play(bool forward, uint64_t shown_ms);
  // Playback speed (1 = real time). Above ~2x the UI cannot show every frame (it refreshes at
  // ~60 Hz), so pictures it would skip are decoded but not copied out of the decoder.
  void SetSpeed(double speed) { speed_ = speed; }
  void Pause(uint64_t shown_ms);
  void Step(bool forward, uint64_t shown_ms);

  // Frame queue for the UI (only frames of the current generation are returned).
  std::optional<PlayerFrame> Front();
  void PopFront();
  std::vector<MetaFrame> TakeMeta();

  TimelineRange Timeline() const;
  PlayerStats Stats() const;
  PlayState State() const;
  std::string Status() const;
  bool Busy() const { return busy_; }
  bool Idle() const;  // no command queued or running

 private:
  enum class CmdType { Configure, Timeline, Peek, Play, Pause, Step };
  struct Cmd {
    CmdType type;
    uint64_t generation = 0;
    uint64_t time_ms = 0;
    bool forward = true;
    bool key_only = false;  // Peek: I-frame only (scrubbing)
    ReaderConfig cfg;
    DecodeMode mode = DecodeMode::Software;
    ID3D11Device* device = nullptr;
  };

  void Post(Cmd c, bool new_generation);
  void Run();
  void Execute(const Cmd& c);
  bool Produce();  // one frame for the current play direction; false at the end of data

  struct Packet {
    uint64_t ts = 0;
    bool key = false;
    Pnx::Media::VideoCodecType codec = Pnx::Media::VideoCodecType::Unknown;
    Pnx::Media::MediaSourceFramePtr data;
  };

  // forward path
  // prefer_next: Seek(Next), else Seek(Prev); with `fallback` the other direction when that fails.
  bool SeekReader(std::shared_ptr<ReaderObject>& reader, uint64_t time_ms, bool prefer_next, bool fallback = true);
  YuvFramePtr DecodeKeyFrame(uint64_t time_ms);
  bool FetchGop(std::shared_ptr<ReaderObject>& reader, uint64_t time_ms, std::vector<Packet>& pkts);
  bool PrepareForward(uint64_t time_ms, YuvFramePtr* at_or_before);
  bool ReadForward();  // one GetNextData call; decoded frames go to carry_
  // reverse path
  bool PrepareReverse(uint64_t time_ms);
  bool LoadPreviousGop();

  void Emit(const YuvFramePtr& f, bool immediate, uint64_t generation);
  void SetStatus(std::string s);
  void Decode(const uint8_t* data, size_t size, uint64_t ts, Pnx::Media::VideoCodecType codec, bool key, std::vector<YuvFramePtr>& out);

  // ---- shared with the UI thread (guarded by mtx_) ----
  mutable std::mutex mtx_;
  std::condition_variable cv_;
  std::deque<Cmd> cmds_;
  std::deque<PlayerFrame> out_;
  std::deque<MetaFrame> meta_out_;
  TimelineRange timeline_;
  PlayerStats stats_;
  std::string status_;
  PlayState state_ = PlayState::Idle;
  std::atomic<uint64_t> generation_{0};
  std::atomic<bool> busy_{false};
  bool quit_ = false;

  // ---- worker-thread state ----
  ReaderConfig cfg_;
  bool configured_ = false;
  StreamDecoder decoder_;
  std::atomic<double> speed_{1.0};
  void UpdateOutputInterval();  // worker thread: decoder output thinning from speed_ and state_
  // HW decode runs on the player's own D3D11 device (same GPU as the UI's). Sharing the UI device
  // made every frame's GPU->CPU copy wait for the UI thread's rendering / vsync (~50 ms per frame).
  ID3D11Device* ui_device_ = nullptr;
  ID3D11Device* own_device_ = nullptr;
  unsigned char cseq_ = 0;
  uint64_t play_generation_ = 0;

  std::shared_ptr<ReaderObject> fwd_reader_;
  bool fwd_ready_ = false;
  bool fwd_have_key_ = false;
  uint64_t last_fed_ms_ = 0;  // newest packet fed to the decoder on the forward path
  int fwd_repeats_ = 0;  // consecutive GetNextData calls without new video
  uint64_t fwd_reseek_ms_ = 0;  // current step past the repeated frame (see ReadForward)
  bool need_begin_ = true;  // flush the decoder at the next I-frame (start of a new packet run)
  uint64_t fwd_anchor_ms_ = 0;  // last frame handed out on the forward path
  std::deque<YuvFramePtr> carry_;

  std::shared_ptr<ReaderObject> rev_reader_;
  bool rev_ready_ = false;
  uint64_t rev_anchor_ms_ = 0;  // last frame handed out on the reverse path
  uint64_t rev_lowest_ms_ = 0;  // oldest packet already decoded
  std::deque<YuvFramePtr> rev_buffer_;  // newest first
  size_t rev_bytes_ = 0;

  std::thread thread_;  // last: started after every member is constructed
};

}  // namespace tester
