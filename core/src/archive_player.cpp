#include "tester/archive_player.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string_view>
#include <typeinfo>

#include <dxgi.h>

#include "archive_manager.h"
#include "blaze_logger.h"
#include "file_searcher.h"
#include "reader_object.h"
#include "tester/settings.h"
#include "tester/time_util.h"

namespace tester {

namespace {

using Clock = std::chrono::steady_clock;
constexpr size_t kForwardQueue = 8;          // decoded frames waiting for the UI (forward)
constexpr size_t kReverseQueue = 16;         // reverse: larger, GOP decodes come in bursts
constexpr size_t kReversePrefetchBelow = 6;  // load the previous GOP when fewer frames remain
constexpr size_t kMaxReverseBytes = size_t(1536) << 20;

double MsSince(Clock::time_point t0) { return std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); }

PnxMediaTime ToPnx(uint64_t ms) {
  PnxMediaTime t;
  t.FromMilliSeconds(ms);
  return t;
}

void Average(double& avg, uint64_t count, double sample) { avg += (sample - avg) / static_cast<double>(std::max<uint64_t>(count, 1)); }

// First / last archive file (by name) below <channel>/YYYY/MM/DD/HH, for one profile.
uint64_t FindEdgeFile(const std::filesystem::path& dir, const std::string& profile, bool oldest, int depth) {
  std::error_code ec;
  std::vector<std::filesystem::path> entries;
  for (auto it = std::filesystem::directory_iterator(dir, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
    const bool is_dir = it->is_directory(ec);
    if (depth < 4 ? is_dir : (!is_dir && it->path().extension() == L".dat"))
      entries.push_back(it->path());
  }
  std::sort(entries.begin(), entries.end());
  if (!oldest)
    std::reverse(entries.begin(), entries.end());
  for (const auto& e : entries) {
    if (depth < 4) {
      if (uint64_t ts = FindEdgeFile(e, profile, oldest, depth + 1))
        return ts;
    } else {
      const std::string name = WideToUtf8(e.filename().wstring());
      if (name.find("_" + profile) == std::string::npos)
        continue;
      if (uint64_t ts = FileSearcher::ParseFileNameToTimestamp(name))
        return ts;
    }
  }
  return 0;
}

// A D3D11 device with video support on the same adapter as `ui` (or the default adapter).
ID3D11Device* CreateDecodeDevice(ID3D11Device* ui) {
  IDXGIAdapter* adapter = nullptr;
  if (ui) {
    IDXGIDevice* dxgi = nullptr;
    if (SUCCEEDED(ui->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgi))) && dxgi) {
      dxgi->GetAdapter(&adapter);
      dxgi->Release();
    }
  }
  ID3D11Device* device = nullptr;
  HRESULT hr = D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                 D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);
  if (adapter)
    adapter->Release();
  return SUCCEEDED(hr) ? device : nullptr;
}

}  // namespace

ArchivePlayer::ArchivePlayer() : thread_([this] { Run(); }) {}

ArchivePlayer::~ArchivePlayer() {
  {
    std::lock_guard<std::mutex> lock(mtx_);
    quit_ = true;
  }
  cv_.notify_all();
  if (thread_.joinable())
    thread_.join();
  if (own_device_)
    own_device_->Release();  // the decoder's FFmpeg context holds its own reference
}

// ---------------------------------------------------------------- UI-thread API

void ArchivePlayer::Post(Cmd c, bool new_generation) {
  {
    std::lock_guard<std::mutex> lock(mtx_);
    if (new_generation) {
      c.generation = ++generation_;
      out_.clear();  // frames of the previous request are no longer wanted
    } else {
      c.generation = generation_;
    }
    if (c.type == CmdType::Peek && !cmds_.empty() && cmds_.back().type == CmdType::Peek)
      cmds_.back() = c;  // only the latest peek matters (e.g. repeated timeline clicks)
    else
      cmds_.push_back(c);
  }
  cv_.notify_all();
}

void ArchivePlayer::Configure(const ReaderConfig& cfg, DecodeMode mode, ID3D11Device* device) {
  Cmd c{CmdType::Configure};
  c.cfg = cfg;
  c.mode = mode;
  c.device = device;
  Post(c, true);
}

void ArchivePlayer::RefreshTimeline() { Post(Cmd{CmdType::Timeline}, false); }

void ArchivePlayer::Peek(uint64_t time_ms) {
  Cmd c{CmdType::Peek};
  c.time_ms = time_ms;
  Post(c, true);
}

void ArchivePlayer::Scrub(uint64_t time_ms) {
  Cmd c{CmdType::Peek};
  c.time_ms = time_ms;
  c.key_only = true;
  Post(c, true);
}

void ArchivePlayer::Play(bool forward, uint64_t shown_ms) {
  Cmd c{CmdType::Play};
  c.forward = forward;
  c.time_ms = shown_ms;
  Post(c, true);
}

void ArchivePlayer::Pause(uint64_t shown_ms) {
  Cmd c{CmdType::Pause};
  c.time_ms = shown_ms;
  Post(c, true);
}

void ArchivePlayer::Step(bool forward, uint64_t shown_ms) {
  Cmd c{CmdType::Step};
  c.forward = forward;
  c.time_ms = shown_ms;
  Post(c, true);
}

std::optional<PlayerFrame> ArchivePlayer::Front() {
  std::lock_guard<std::mutex> lock(mtx_);
  while (!out_.empty() && out_.front().generation != generation_)
    out_.pop_front();
  if (out_.empty())
    return std::nullopt;
  return out_.front();
}

void ArchivePlayer::PopFront() {
  {
    std::lock_guard<std::mutex> lock(mtx_);
    if (!out_.empty())
      out_.pop_front();
  }
  cv_.notify_all();  // room for the next frame
}

std::vector<MetaFrame> ArchivePlayer::TakeMeta() {
  std::lock_guard<std::mutex> lock(mtx_);
  std::vector<MetaFrame> v(std::make_move_iterator(meta_out_.begin()), std::make_move_iterator(meta_out_.end()));
  meta_out_.clear();
  return v;
}

bool ArchivePlayer::Idle() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return cmds_.empty() && !busy_;
}

TimelineRange ArchivePlayer::Timeline() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return timeline_;
}

PlayerStats ArchivePlayer::Stats() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return stats_;
}

PlayState ArchivePlayer::State() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return state_;
}

std::string ArchivePlayer::Status() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return status_;
}

// ---------------------------------------------------------------- worker thread

void ArchivePlayer::SetStatus(std::string s) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (finding_in_command_ && !stats_.last_finding.empty())
    s += " | " + stats_.last_finding + " (archive_manager)";
  status_ = std::move(s);
}

void ArchivePlayer::Emit(const YuvFramePtr& f, bool immediate, uint64_t generation) {
  std::lock_guard<std::mutex> lock(mtx_);
  out_.push_back({generation, immediate, f});
}

void ArchivePlayer::Run() {
  std::unique_lock<std::mutex> lock(mtx_);
  while (true) {
    cv_.wait(lock, [&] {
      const bool playing = state_ == PlayState::Playing || state_ == PlayState::Reverse;
      const size_t limit = state_ == PlayState::Reverse ? kReverseQueue : kForwardQueue;
      return quit_ || !cmds_.empty() || (playing && out_.size() < limit);
    });
    if (quit_)
      break;
    if (!cmds_.empty()) {
      Cmd c = std::move(cmds_.front());
      cmds_.pop_front();
      busy_ = true;
      lock.unlock();
      try {
        Execute(c);
      } catch (const std::exception& e) {  // archive_manager may throw; keep the player alive
        SetStatus(std::string("exception: ") + e.what());
      } catch (...) {
        SetStatus("unknown exception");
      }
      busy_ = false;
      lock.lock();
      continue;
    }
    lock.unlock();
    bool ok = false;
    try {
      ok = Produce();
    } catch (const std::exception& e) {
      SetStatus(std::string("exception: ") + e.what());
    } catch (...) {
      SetStatus("unknown exception");
    }
    lock.lock();
    if (!ok && (state_ == PlayState::Playing || state_ == PlayState::Reverse)) {
      state_ = PlayState::Ended;
      if (status_.rfind("exception", 0) != 0 && status_.rfind("stopped", 0) != 0)
        status_ = "end of data";
    }
  }
}

void ArchivePlayer::UpdateOutputInterval() {
  bool playing;
  {
    std::lock_guard<std::mutex> lock(mtx_);
    playing = state_ == PlayState::Playing || state_ == PlayState::Reverse;
  }
  // The UI shows at most ~60 pictures per second; keep a 25 % margin so it always has one per refresh.
  constexpr double kUiFps = 60.0 / 0.75;
  const double speed = speed_;
  decoder_.SetOutputInterval(playing && speed > 2.0 ? static_cast<uint64_t>(speed * 1000.0 / kUiFps) : 0);
}

void ArchivePlayer::Decode(const uint8_t* data, size_t size, uint64_t ts, Pnx::Media::VideoCodecType codec, bool key,
                           std::vector<YuvFramePtr>& out) {
  std::string err;
  if (key && (need_begin_ || !decoder_.IsOpen() || codec != decoder_.Codec())) {
    need_begin_ = false;
    if (!decoder_.Begin(codec, err)) {
      SetStatus("decoder: " + err);
      return;
    }
  }
  const auto t0 = Clock::now();
  const size_t before = out.size();
  decoder_.Push(data, size, ts, out, err);
  const double ms = MsSince(t0);
  std::lock_guard<std::mutex> lock(mtx_);
  stats_.frames_decoded += out.size() - before;
  Average(stats_.avg_decode_ms, stats_.frames_decoded ? stats_.frames_decoded : 1, ms);
  stats_.hardware = decoder_.Hardware();
  stats_.fallback = decoder_.FallbackReason();
  stats_.frames_not_output = decoder_.Times().not_output;
  if (const auto& t = decoder_.Times(); t.frames) {
    stats_.avg_codec_ms = t.decode / static_cast<double>(t.frames);
    stats_.avg_transfer_ms = t.transfer / static_cast<double>(t.frames);
    stats_.avg_copy_ms = t.copy / static_cast<double>(t.frames);
  }
}

// ---------------------------------------------------------------- reading
//
// The archive_manager read API is used the way it is designed (archive_define.h):
//   forward:  Seek(Prev, t) -> GetStreamGop(Target) = the GOP from its I-frame up to t -> GetNextData ...
//   backward: Seek(Prev, t) -> GetStreamGop(Target) -> GetPrevData ... (one older GOP per call)
// Results that break that contract (frames repeated or out of order, GetPrevData ending although
// older recordings exist, a Seek failing inside the recorded range, a GOP not starting with its
// I-frame) are findings: logged, counted and shown in the status. They are never worked around,
// so the module's bugs stay visible.

namespace {
size_t PacketHash(const Pnx::Media::MediaSourceFrame& f) {
  const size_t n = std::min<size_t>(f.dataSize(), 512);
  return std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char*>(f.data()), n));
}
}  // namespace

void ArchivePlayer::Finding(const std::string& text, bool stops) {
  BLAZE_LOG_WARN("[Player] archive_manager: {}", text);
  std::lock_guard<std::mutex> lock(mtx_);
  ++stats_.findings;
  stats_.last_finding = text;
  status_ = std::string(stops ? "stopped: " : "") + text + " (archive_manager)";
  finding_in_command_ = true;
}

void ArchivePlayer::PushMeta(uint64_t ts, const uint8_t* data, size_t size) {
  std::string_view text(reinterpret_cast<const char*>(data), size);
  MetaFrame mf;
  mf.timestamp_ms = ts;
  const auto t_parse = Clock::now();
  mf.boxes = ParseOnvifBoxes(text, &mf.source);
  const double parse_ms = MsSince(t_parse);
  std::lock_guard<std::mutex> lock(mtx_);
  ++stats_.meta_packets;
  Average(stats_.avg_meta_parse_ms, stats_.meta_packets, parse_ms);
  meta_out_.push_back(std::move(mf));
  while (meta_out_.size() > 4000)
    meta_out_.pop_front();
}

bool ArchivePlayer::SeekAt(std::shared_ptr<ReaderObject>& reader, uint64_t time_ms, bool nearest) {
  ArchiveManager* am = AcquireArchiveManagerFor(cfg_);
  reader = std::make_shared<ReaderObject>(MediaProfile(cfg_.profile));
  if (am->Seek(cfg_.channel_id, ToPnx(time_ms), kArchiveReadPrev, reader))
    return true;
  TimelineRange tl;
  {
    std::lock_guard<std::mutex> lock(mtx_);
    tl = timeline_;
  }
  if (tl.valid && time_ms >= tl.begin_ms) {
    {
      std::lock_guard<std::mutex> lock(mtx_);
      ++stats_.seek_failures;
    }
    Finding("Seek(Prev) found nothing at " + FormatLocal(time_ms) + " although recordings start at " + FormatLocal(tl.begin_ms), false);
  }
  if (!nearest) {
    reader.reset();
    return false;
  }
  // Nothing at or before time_ms (before the first recording): the nearest recording is the next one.
  reader = std::make_shared<ReaderObject>(MediaProfile(cfg_.profile));
  if (am->Seek(cfg_.channel_id, ToPnx(time_ms), kArchiveReadNext, reader))
    return true;
  reader.reset();
  return false;
}

std::vector<ArchivePlayer::Packet> ArchivePlayer::TakePackets(const std::shared_ptr<BaseBuffer>& buf, const char* call, bool meta) {
  std::vector<Packet> pkts;
  std::vector<std::shared_ptr<StreamBuffer>> list;
  if (auto chunk = std::dynamic_pointer_cast<ArchiveChunkBuffer>(buf)) {
    for (auto b = chunk->PopQueue(); b != nullptr; b = chunk->PopQueue())
      list.push_back(b);
  } else if (auto sb = std::dynamic_pointer_cast<StreamBuffer>(buf)) {
    list.push_back(sb);
  }
  for (const auto& b : list) {
    if (!b || !b->buffer)
      continue;
    if (b->archive_type == kArchiveTypeMeta) {
      if (meta)
        PushMeta(b->timestamp_msec, b->buffer->data(), b->buffer->dataSize());
      continue;
    }
    auto vd = std::dynamic_pointer_cast<VideoData>(b);
    if (!vd)
      continue;
    if (!pkts.empty() && b->timestamp_msec <= pkts.back().ts) {
      {
        std::lock_guard<std::mutex> lock(mtx_);
        ++stats_.order_errors;
      }
      Finding(std::string(call) + " returned frames out of order (" + FormatLocal(b->timestamp_msec) + " after " + FormatLocal(pkts.back().ts) + ")",
              false);
    }
    pkts.push_back({b->timestamp_msec, vd->archive_header.frameType == Pnx::Media::VideoFrameType::I_FRAME, vd->archive_header.codecType, vd->buffer});
  }
  if (!pkts.empty() && !pkts.front().key) {
    {
      std::lock_guard<std::mutex> lock(mtx_);
      ++stats_.gop_without_key;
    }
    Finding(std::string(call) + " returned a GOP that starts with a P-frame (" + FormatLocal(pkts.front().ts) + ")", false);
  }
  return pkts;
}

// Scrubbing: the I-frame of the GOP holding time_ms.
YuvFramePtr ArchivePlayer::DecodeKeyFrame(uint64_t time_ms) {
  PlayerStats::SeekTiming tm;
  const auto t_start = Clock::now();
  auto record = [&] {
    tm.total = MsSince(t_start);
    std::lock_guard<std::mutex> lock(mtx_);
    stats_.last_seek = tm;
  };
  std::vector<Packet> gop;
  std::shared_ptr<ReaderObject> side;
  if (SeekAt(side, time_ms, true))
    gop = TakePackets(AcquireArchiveManagerFor(cfg_)->GetStreamGop(kArchiveChunkReadFull, side), "GetStreamGop", false);
  tm.seek_gop = MsSince(t_start);
  auto key = std::find_if(gop.begin(), gop.end(), [](const Packet& p) { return p.key; });
  if (key == gop.end()) {
    record();
    return nullptr;
  }
  std::vector<YuvFramePtr> frames;
  need_begin_ = true;
  const auto t0 = Clock::now();
  Decode(key->data->data(), key->data->dataSize(), key->ts, key->codec, true, frames);
  if (frames.empty())
    decoder_.Drain(frames);  // a decoder that holds the picture back returns it now
  need_begin_ = true;        // the next run of packets starts with a fresh decoder state
  tm.decode = MsSince(t0);
  tm.decoded = static_cast<int>(frames.size());
  record();
  return frames.empty() ? nullptr : frames.back();
}

void ArchivePlayer::FeedForward(const Packet& p, std::vector<YuvFramePtr>& out) {
  if (!fwd_have_key_ && !p.key) {
    std::lock_guard<std::mutex> lock(mtx_);
    ++stats_.skipped_until_key;  // cannot be decoded without its I-frame
    return;
  }
  fwd_have_key_ = true;
  last_fed_ms_ = p.ts;
  last_fed_size_ = p.data->dataSize();
  last_fed_hash_ = PacketHash(*p.data);
  Decode(p.data->data(), p.data->dataSize(), p.ts, p.codec, p.key, out);
}

bool ArchivePlayer::PrepareForward(uint64_t time_ms, YuvFramePtr* shown) {
  fwd_ready_ = false;
  fwd_failed_ = false;
  fwd_have_key_ = false;
  need_begin_ = true;  // new run of packets: flush the decoder at the first I-frame
  last_fed_ms_ = 0;
  last_fed_size_ = last_fed_hash_ = 0;
  carry_.clear();

  PlayerStats::SeekTiming tm;
  const auto t_start = Clock::now();
  // The reader is positioned at the frame at (or just before) time_ms. GetStreamGop(Target) returns its
  // GOP from the I-frame up to that frame, and GetNextData continues after it on the same reader.
  std::vector<Packet> gop;
  if (SeekAt(fwd_reader_, time_ms, true))
    gop = TakePackets(AcquireArchiveManagerFor(cfg_)->GetStreamGop(kArchiveChunkReadTarget, fwd_reader_), "GetStreamGop");
  tm.seek_gop = MsSince(t_start);
  if (gop.empty()) {
    fwd_reader_.reset();
    tm.total = MsSince(t_start);
    {
      std::lock_guard<std::mutex> lock(mtx_);
      stats_.last_seek = tm;
    }
    SetStatus("no recording near " + FormatLocal(time_ms));
    return false;
  }
  const auto t0 = Clock::now();
  std::vector<YuvFramePtr> frames;
  for (const auto& p : gop)
    FeedForward(p, frames);
  tm.decode = MsSince(t0);
  tm.decoded = static_cast<int>(frames.size());
  YuvFramePtr last = frames.empty() ? nullptr : frames.back();
  bool drained = false;
  if (shown && !last) {
    // A decoder that holds pictures back returns them now; it restarts at the next I-frame then.
    decoder_.Drain(frames);
    if (!frames.empty())
      last = frames.back();
    need_begin_ = true;
    fwd_have_key_ = false;
    drained = true;
  }
  if (shown)
    *shown = last;
  tm.total = MsSince(t_start);
  {
    std::lock_guard<std::mutex> lock(mtx_);
    stats_.last_seek = tm;
  }
  // Pictures up to here are on screen: the target frame (the last packet of the GOP). A frame-threaded
  // decoder (playback) returns them late, so its newest output so far is no anchor.
  fwd_anchor_ms_ = shown && last ? last->timestamp_ms : gop.back().ts;
  fwd_ready_ = !drained && fwd_have_key_;
  return shown ? last != nullptr : fwd_ready_;
}

bool ArchivePlayer::ReadForward() {
  if (fwd_failed_ || !fwd_reader_)
    return false;
  ArchiveManager* am = AcquireArchiveManagerFor(cfg_);
  const auto t0 = Clock::now();
  std::shared_ptr<PnxMediaDataGroup> group = am->GetNextData(fwd_reader_, cseq_++, kArchiveTypeNone);
  {
    std::lock_guard<std::mutex> lock(mtx_);
    ++stats_.next_calls;
    Average(stats_.avg_next_ms, stats_.next_calls, MsSince(t0));
  }
  if (!group)
    return false;  // end of data
  std::vector<YuvFramePtr> frames;
  while (group->GetNumber() > 0) {
    std::shared_ptr<PnxMediaData> d = group->PopFront();
    if (!d || !d->data)
      continue;
    const uint64_t ts = d->time_info.ToMilliSeconds();
    if (d->type == Pnx::Media::MediaType::MetaData) {
      PushMeta(ts, d->data->data(), d->data->dataSize());
      continue;
    }
    auto v = std::dynamic_pointer_cast<Pnx::Media::VideoSourceFrame>(d->data);
    if (d->type != Pnx::Media::MediaType::Video || !v)
      continue;
    // GetNextData must deliver every frame once, in order.
    if (last_fed_ms_ && ts <= last_fed_ms_) {
      const bool again = ts == last_fed_ms_ && v->dataSize() == last_fed_size_ && PacketHash(*v) == last_fed_hash_;
      if (ts < last_fed_ms_ || again) {
        {
          std::lock_guard<std::mutex> lock(mtx_);
          ++stats_.ts_regressions;
        }
        Finding(again ? "GetNextData returned the frame at " + FormatLocal(ts) + " again"
                      : "GetNextData went back to " + FormatLocal(ts) + " after " + FormatLocal(last_fed_ms_),
                true);
        fwd_failed_ = true;
        break;
      }
      std::lock_guard<std::mutex> lock(mtx_);
      ++stats_.same_timestamps;  // another frame with the same timestamp: decoded as it comes
    }
    FeedForward({ts, v->frameType == Pnx::Media::VideoFrameType::I_FRAME, v->codecType, d->data}, frames);
  }
  for (auto& f : frames)
    carry_.push_back(std::move(f));
  return !fwd_failed_;
}

YuvFramePtr ArchivePlayer::NextForwardFrame(bool interruptible, bool& waiting) {
  waiting = false;
  auto take = [&]() -> YuvFramePtr {
    // Pictures at or before the anchor are on screen already (the GOP decoded again to start).
    while (!carry_.empty() && carry_.front()->timestamp_ms <= fwd_anchor_ms_)
      carry_.pop_front();
    if (carry_.empty())
      return nullptr;
    YuvFramePtr f = carry_.front();
    carry_.pop_front();
    return f;
  };
  while (true) {
    if (YuvFramePtr f = take())
      return f;
    if (interruptible) {
      std::lock_guard<std::mutex> lock(mtx_);
      if (quit_ || !cmds_.empty()) {
        waiting = true;
        return nullptr;
      }
    }
    if (!ReadForward()) {
      // End of data or stopped: a frame-threaded decoder still holds the last pictures.
      std::vector<YuvFramePtr> rest;
      decoder_.Drain(rest);
      need_begin_ = true;
      fwd_have_key_ = false;
      fwd_ready_ = false;
      for (auto& f : rest)
        carry_.push_back(std::move(f));
      return take();
    }
  }
}

void ArchivePlayer::BufferReverse(std::vector<YuvFramePtr>& frames) {
  std::sort(frames.begin(), frames.end(), [](const auto& a, const auto& b) { return a->timestamp_ms > b->timestamp_ms; });
  for (auto& f : frames) {
    rev_bytes_ += f->Bytes();
    rev_buffer_.push_back(std::move(f));
  }
  std::lock_guard<std::mutex> lock(mtx_);
  stats_.reverse_buffered = rev_buffer_.size();
  stats_.reverse_buffered_mb = rev_bytes_ >> 20;
}

bool ArchivePlayer::PrepareReverse(uint64_t time_ms) {
  rev_ready_ = false;
  rev_failed_ = false;
  rev_buffer_.clear();
  rev_bytes_ = 0;
  // The frames of the current GOP before time_ms (the frame at time_ms is on screen); GetPrevData on
  // the same reader then returns the older GOPs.
  std::vector<Packet> gop;
  if (SeekAt(rev_reader_, time_ms, false))
    gop = TakePackets(AcquireArchiveManagerFor(cfg_)->GetStreamGop(kArchiveChunkReadTarget, rev_reader_), "GetStreamGop");
  if (gop.empty()) {
    rev_reader_.reset();
    SetStatus("no recording at or before " + FormatLocal(time_ms));
    return false;
  }
  std::vector<YuvFramePtr> frames;
  need_begin_ = true;  // each GOP is decoded on its own
  bool have_key = false;
  for (const auto& p : gop) {
    if (p.ts >= time_ms)
      break;
    if (!have_key && !p.key)
      continue;
    have_key = true;
    Decode(p.data->data(), p.data->dataSize(), p.ts, p.codec, p.key, frames);
  }
  decoder_.Drain(frames);
  fwd_ready_ = false;  // the decoder no longer continues the forward stream
  BufferReverse(frames);
  rev_lowest_ms_ = gop.front().ts;
  rev_anchor_ms_ = time_ms;
  rev_ready_ = true;
  return true;
}

bool ArchivePlayer::LoadPreviousGop() {
  if (rev_bytes_ > kMaxReverseBytes)
    return !rev_buffer_.empty();
  if (rev_failed_ || !rev_reader_)
    return false;
  ArchiveManager* am = AcquireArchiveManagerFor(cfg_);
  const auto t0 = Clock::now();
  std::shared_ptr<BaseBuffer> buf = am->GetPrevData(rev_reader_, kArchiveTypeFrameVideo);
  {
    std::lock_guard<std::mutex> lock(mtx_);
    ++stats_.prev_calls;
    Average(stats_.avg_prev_ms, stats_.prev_calls, MsSince(t0));
  }
  if (!buf) {
    rev_failed_ = true;
    TimelineRange tl;
    {
      std::lock_guard<std::mutex> lock(mtx_);
      tl = timeline_;
    }
    if (tl.valid && rev_lowest_ms_ > tl.begin_ms) {
      {
        std::lock_guard<std::mutex> lock(mtx_);
        ++stats_.prev_null_early;
      }
      Finding("GetPrevData returned null before " + FormatLocal(rev_lowest_ms_) + " although recordings start at " + FormatLocal(tl.begin_ms), true);
    }
    return false;  // start of data
  }
  std::vector<Packet> pkts = TakePackets(buf, "GetPrevData");
  if (pkts.empty() || pkts.back().ts >= rev_lowest_ms_) {
    // Every call must return a GOP older than the frames already played.
    rev_failed_ = true;
    {
      std::lock_guard<std::mutex> lock(mtx_);
      ++stats_.prev_regressions;
    }
    Finding(pkts.empty() ? std::string("GetPrevData returned no video")
                         : "GetPrevData returned " + FormatLocal(pkts.front().ts) + " ~ " + FormatLocal(pkts.back().ts) + ", not older than " +
                               FormatLocal(rev_lowest_ms_),
            true);
    return false;
  }
  if (rev_lowest_ms_ - pkts.back().ts > 1000) {
    std::lock_guard<std::mutex> lock(mtx_);
    ++stats_.gaps;
  }
  rev_lowest_ms_ = pkts.front().ts;
  // Decode the whole GOP in one pass, then hand the pictures out newest first.
  std::vector<YuvFramePtr> frames;
  need_begin_ = true;  // each GOP is decoded on its own
  bool have_key = false;
  for (const auto& p : pkts) {
    if (!have_key && !p.key)
      continue;
    have_key = true;
    Decode(p.data->data(), p.data->dataSize(), p.ts, p.codec, p.key, frames);
  }
  decoder_.Drain(frames);
  fwd_ready_ = false;
  BufferReverse(frames);
  return true;
}

bool ArchivePlayer::Produce() {
  bool reverse;
  {
    std::lock_guard<std::mutex> lock(mtx_);
    if (state_ != PlayState::Playing && state_ != PlayState::Reverse)
      return true;
    reverse = state_ == PlayState::Reverse;
  }
  UpdateOutputInterval();
  if (!reverse) {
    bool waiting = false;
    YuvFramePtr f = NextForwardFrame(true, waiting);
    if (!f)
      return waiting;  // a command is waiting: keep the state; otherwise end of data / stopped
    if (fwd_anchor_ms_ && f->timestamp_ms - fwd_anchor_ms_ > 1000) {
      std::lock_guard<std::mutex> lock(mtx_);
      ++stats_.gaps;
    }
    fwd_anchor_ms_ = f->timestamp_ms;
    Emit(f, false, play_generation_);
    return true;
  }
  while (rev_buffer_.empty()) {
    {
      std::lock_guard<std::mutex> lock(mtx_);
      if (quit_ || !cmds_.empty())
        return true;
    }
    if (!LoadPreviousGop())
      return false;
  }
  YuvFramePtr f = rev_buffer_.front();
  rev_buffer_.pop_front();
  rev_bytes_ -= std::min(rev_bytes_, f->Bytes());
  rev_anchor_ms_ = f->timestamp_ms;
  Emit(f, false, play_generation_);
  if (rev_buffer_.size() < kReversePrefetchBelow)
    LoadPreviousGop();  // decode the next older GOP before the buffer runs dry
  std::lock_guard<std::mutex> lock(mtx_);
  stats_.reverse_buffered = rev_buffer_.size();
  stats_.reverse_buffered_mb = rev_bytes_ >> 20;
  return true;
}

void ArchivePlayer::Execute(const Cmd& c) {
  {
    std::lock_guard<std::mutex> lock(mtx_);
    finding_in_command_ = false;
  }
  decoder_.SetOutputInterval(0);  // exact pictures for peek / step / play preparation
  // Software decoding: frame threads (all cores) while playing; peek / step need each picture right
  // after its packet (low delay). Takes effect when the decoder restarts at the next I-frame.
  decoder_.SetThreading(c.type == CmdType::Play ? StreamDecoder::Threading::Throughput : StreamDecoder::Threading::LowDelay);
  auto set_state = [&](PlayState s) {
    std::lock_guard<std::mutex> lock(mtx_);
    state_ = s;
  };
  switch (c.type) {
    case CmdType::Configure: {
      cfg_ = c.cfg;
      if (c.mode == DecodeMode::Hardware && (!own_device_ || c.device != ui_device_)) {
        if (own_device_)
          own_device_->Release();
        ui_device_ = c.device;
        own_device_ = CreateDecodeDevice(c.device);
      }
      // Fall back to the UI device only if a separate device could not be created.
      decoder_.SetMode(c.mode, own_device_ ? own_device_ : c.device);
      fwd_reader_.reset();
      rev_reader_.reset();
      fwd_ready_ = rev_ready_ = false;
      fwd_failed_ = rev_failed_ = false;
      carry_.clear();
      rev_buffer_.clear();
      rev_bytes_ = 0;
      configured_ = true;
      std::lock_guard<std::mutex> lock(mtx_);
      state_ = PlayState::Idle;
      stats_ = PlayerStats{};
      meta_out_.clear();
      return;
    }
    case CmdType::Timeline: {
      if (!configured_)
        return;
      SetStatus("refreshing timeline...");
      TimelineRange r;
      const std::string profile = MediaProfile(cfg_.profile).ToString();
      uint64_t begin = UINT64_MAX, last_start = 0;
      for (const auto& drive : cfg_.drives) {
        std::filesystem::path root = std::filesystem::path(Utf8ToWide(drive)) / std::filesystem::path(Utf8ToWide(cfg_.base_directory)) /
                                     std::filesystem::path(Utf8ToWide(cfg_.channel_id));
        const uint64_t oldest = FindEdgeFile(root, profile, true, 0);
        const uint64_t newest = FindEdgeFile(root, profile, false, 0);
        if (!oldest)
          continue;
        ++r.drives_with_data;
        begin = std::min(begin, oldest);
        last_start = std::max(last_start, newest);
      }
      if (r.drives_with_data == 0) {
        r.message = "no " + profile + " recording of this channel on " + JoinList(cfg_.drives);
      } else {
        // End of the recording: last GOP before "now" (more precise than the newest file's start).
        uint64_t end = last_start;
        std::shared_ptr<ReaderObject> probe;
        if (SeekAt(probe, NowEpochMs(), false)) {
          auto gop = TakePackets(AcquireArchiveManagerFor(cfg_)->GetStreamGop(kArchiveChunkReadFull, probe), "GetStreamGop", false);
          if (!gop.empty())
            end = std::max(end, gop.back().ts);
        }
        r.valid = true;
        r.begin_ms = begin;
        r.end_ms = std::max(end, begin);
        r.message = profile + ", " + std::to_string(r.drives_with_data) + " drive(s): " + FormatLocal(r.begin_ms) + " ~ " + FormatLocal(r.end_ms);
      }
      {
        std::lock_guard<std::mutex> lock(mtx_);
        timeline_ = r;
      }
      SetStatus(r.message);
      return;
    }
    case CmdType::Peek: {
      set_state(PlayState::Idle);
      rev_ready_ = false;
      if (c.key_only) {
        fwd_ready_ = false;  // the forward reader is not positioned: Play prepares it again
        if (YuvFramePtr k = DecodeKeyFrame(c.time_ms)) {
          fwd_anchor_ms_ = k->timestamp_ms;
          Emit(k, true, c.generation);
          SetStatus("scrub " + FormatLocal(k->timestamp_ms) + " (I-frame)");
        } else {
          SetStatus("no frame near " + FormatLocal(c.time_ms));
        }
        return;
      }
      YuvFramePtr f;
      PrepareForward(c.time_ms, &f);
      if (f) {
        fwd_anchor_ms_ = f->timestamp_ms;
        Emit(f, true, c.generation);
        SetStatus("peek " + FormatLocal(f->timestamp_ms));
      } else {
        SetStatus("no frame near " + FormatLocal(c.time_ms));
      }
      return;
    }
    case CmdType::Play: {
      play_generation_ = c.generation;
      const uint64_t anchor = c.time_ms;
      if (c.forward) {
        // A decoder switching to frame threads restarts at the GOP's I-frame: prepare again.
        if (!fwd_ready_ || fwd_anchor_ms_ != anchor || decoder_.ThreadingPending())
          PrepareForward(anchor, nullptr);  // frames up to `anchor` were already shown
        rev_ready_ = false;
        set_state(fwd_ready_ ? PlayState::Playing : PlayState::Ended);
        if (fwd_ready_)
          SetStatus("playing");
      } else {
        if (!rev_ready_ || rev_anchor_ms_ != anchor)
          PrepareReverse(anchor);
        set_state(rev_ready_ ? PlayState::Reverse : PlayState::Ended);
        if (rev_ready_)
          SetStatus("playing backwards");
      }
      return;
    }
    case CmdType::Pause:
      set_state(PlayState::Idle);
      SetStatus("paused");
      return;
    case CmdType::Step: {
      set_state(PlayState::Idle);
      const uint64_t anchor = c.time_ms;
      YuvFramePtr f;
      if (c.forward) {
        if (!fwd_ready_ || fwd_anchor_ms_ != anchor)
          PrepareForward(anchor, nullptr);
        bool waiting = false;
        if (fwd_ready_ || !carry_.empty())
          f = NextForwardFrame(false, waiting);
        if (f)
          fwd_anchor_ms_ = f->timestamp_ms;
        rev_ready_ = false;
      } else {
        if (!rev_ready_ || rev_anchor_ms_ != anchor)
          PrepareReverse(anchor);
        while (rev_ready_ && rev_buffer_.empty()) {
          if (!LoadPreviousGop())
            break;
        }
        if (!rev_buffer_.empty()) {
          f = rev_buffer_.front();
          rev_buffer_.pop_front();
          rev_bytes_ -= std::min(rev_bytes_, f->Bytes());
          rev_anchor_ms_ = f->timestamp_ms;
        }
      }
      if (f) {
        Emit(f, true, c.generation);
        SetStatus(std::string("step ") + (c.forward ? "+1" : "-1") + ": " + FormatLocal(f->timestamp_ms));
      } else if (!finding_in_command_) {
        SetStatus(c.forward ? "end of data" : "start of data");
      }
      return;
    }
  }
}

}  // namespace tester
