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
constexpr int kMaxReadsToTarget = 3000;      // GetNextData calls allowed while seeking to a frame
constexpr int kRepeatsBeforeReseek = 3;      // GetNextData calls returning nothing new before seeking past
constexpr uint64_t kMaxReseekMs = 24ull * 3600 * 1000;  // give up (end of data) beyond this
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

bool ArchivePlayer::SeekReader(std::shared_ptr<ReaderObject>& reader, uint64_t time_ms, bool prefer_next, bool fallback) {
  ArchiveManager* am = AcquireArchiveManagerFor(cfg_);
  const ArchiveReadType first = prefer_next ? kArchiveReadNext : kArchiveReadPrev;
  const ArchiveReadType second = prefer_next ? kArchiveReadPrev : kArchiveReadNext;
  reader = std::make_shared<ReaderObject>(MediaProfile(cfg_.profile));
  if (am->Seek(cfg_.channel_id, ToPnx(time_ms), first, reader))
    return true;
  if (!fallback)
    return false;
  reader = std::make_shared<ReaderObject>(MediaProfile(cfg_.profile));
  return am->Seek(cfg_.channel_id, ToPnx(time_ms), second, reader);
}

// The whole GOP holding `time_ms`, from its I-frame (ArchiveManager positions a Seek at the
// requested frame, i.e. inside the GOP, so GetNextData alone never returns that I-frame).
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
  const bool have_gop = FetchGop(side, time_ms, gop);
  tm.seek_gop = MsSince(t_start);
  if (!have_gop) {
    record();
    return nullptr;
  }
  auto key = std::find_if(gop.begin(), gop.end(), [](const Packet& p) { return p.key; });
  if (key == gop.end())
    return nullptr;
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

bool ArchivePlayer::FetchGop(std::shared_ptr<ReaderObject>& reader, uint64_t time_ms, std::vector<Packet>& pkts) {
  pkts.clear();
  if (!SeekReader(reader, time_ms, false))
    return false;
  auto gop = AcquireArchiveManagerFor(cfg_)->GetStreamGop(kArchiveChunkReadFull, reader);
  if (!gop)
    return false;
  for (auto b = gop->PopQueue(); b != nullptr; b = gop->PopQueue()) {
    auto vd = std::dynamic_pointer_cast<VideoData>(b);
    if (!vd || !vd->buffer)
      continue;
    pkts.push_back({b->timestamp_msec, vd->archive_header.frameType == Pnx::Media::VideoFrameType::I_FRAME, vd->archive_header.codecType, vd->buffer});
  }
  std::sort(pkts.begin(), pkts.end(), [](const Packet& a, const Packet& b) { return a.ts < b.ts; });
  return !pkts.empty();
}

bool ArchivePlayer::ReadForward() {
  ArchiveManager* am = AcquireArchiveManagerFor(cfg_);
  const auto t0 = Clock::now();
  std::shared_ptr<PnxMediaDataGroup> group = am->GetNextData(fwd_reader_, cseq_++, kArchiveTypeNone);
  {
    std::lock_guard<std::mutex> lock(mtx_);
    ++stats_.next_calls;
    Average(stats_.avg_next_ms, stats_.next_calls, MsSince(t0));
  }
  if (!group)
    return false;
  std::vector<YuvFramePtr> frames;
  bool jumped_back = false;
  bool progressed = false;  // video newer than anything fed so far (fed, or waiting for its I-frame)
  while (group->GetNumber() > 0) {
    std::shared_ptr<PnxMediaData> d = group->PopFront();
    if (!d || !d->data)
      continue;
    const uint64_t ts = d->time_info.ToMilliSeconds();
    if (d->type == Pnx::Media::MediaType::MetaData) {
      std::string_view text(reinterpret_cast<const char*>(d->data->data()), d->data->dataSize());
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
      continue;
    }
    auto v = std::dynamic_pointer_cast<Pnx::Media::VideoSourceFrame>(d->data);
    if (d->type != Pnx::Media::MediaType::Video || !v)
      continue;
    // Forward playback never goes back: older data is never fed (also after the decoder was drained).
    if (last_fed_ms_ && ts <= last_fed_ms_) {
      if (last_fed_ms_ - ts > 1000)
        jumped_back = true;  // the reader went backwards (archive_manager)
      continue;              // otherwise: already decoded (overlap with the GOP fetched for the seek)
    }
    progressed = true;
    const bool key = v->frameType == Pnx::Media::VideoFrameType::I_FRAME;
    if (!fwd_have_key_ && !key) {
      std::lock_guard<std::mutex> lock(mtx_);
      ++stats_.skipped_until_key;  // cannot be decoded without its I-frame
      continue;
    }
    fwd_have_key_ = true;
    last_fed_ms_ = ts;
    Decode(v->data(), v->dataSize(), ts, v->codecType, key, frames);
  }
  for (auto& f : frames)
    carry_.push_back(std::move(f));
  // archive_manager stalls forward reading in two ways (see the reader tests):
  //  - after Seek(Next) at the last frame before a recording gap, GetNextData returns that frame again
  //    and again, and so does a Seek(Next) shortly after it (still inside that file's range);
  //  - GetNextData (or a Seek that fell back to Prev) jumps back in time.
  // Either way nothing newer arrives. A Seek(Next) inside the gap lands on the next recording, so seek
  // again further and further past the last frame (1 ms, 1 s, 2 s, 4 s, ...): the first seek that gets
  // out lands at the next recording's start, so no data is skipped.
  if (jumped_back) {
    std::lock_guard<std::mutex> lock(mtx_);
    ++stats_.ts_regressions;
  }
  if (progressed || !last_fed_ms_) {
    fwd_repeats_ = 0;
    fwd_reseek_ms_ = 0;
  } else if (++fwd_repeats_ >= kRepeatsBeforeReseek || jumped_back) {
    fwd_repeats_ = 0;
    {
      std::lock_guard<std::mutex> lock(mtx_);
      ++stats_.next_repeats;
    }
    // Seek(Next) only: a fallback to Seek(Prev) would go back again. A failed Seek(Next) moves further.
    while (true) {
      fwd_reseek_ms_ = fwd_reseek_ms_ == 0 ? 1 : fwd_reseek_ms_ == 1 ? 1000 : fwd_reseek_ms_ * 2;
      if (fwd_reseek_ms_ > kMaxReseekMs)
        return false;  // nothing after it: end of data
      const bool ok = SeekReader(fwd_reader_, last_fed_ms_ + fwd_reseek_ms_, true, false);
      BLAZE_LOG_WARN("[Player] GetNextData {} after {} (archive_manager); Seek(Next) +{} ms {}", jumped_back ? "went back" : "repeats",
                     last_fed_ms_, fwd_reseek_ms_, ok ? "ok" : "failed");
      if (ok)
        break;
    }
  }
  return true;
}

bool ArchivePlayer::PrepareForward(uint64_t time_ms, YuvFramePtr* at_or_before) {
  fwd_ready_ = false;
  fwd_have_key_ = false;
  need_begin_ = true;  // new run of packets: flush the decoder at the first I-frame
  last_fed_ms_ = 0;
  fwd_repeats_ = 0;
  fwd_reseek_ms_ = 0;
  carry_.clear();

  PlayerStats::SeekTiming tm;
  const auto t_start = Clock::now();
  // 1) Decode the GOP holding time_ms up to that time -> exact frame, decoder primed.
  YuvFramePtr last_le;
  std::vector<Packet> gop;
  std::shared_ptr<ReaderObject> side;
  auto t0 = Clock::now();
  const bool have_gop = FetchGop(side, time_ms, gop);
  tm.seek_gop = MsSince(t0);
  t0 = Clock::now();
  if (have_gop) {
    std::vector<YuvFramePtr> frames;
    for (const auto& p : gop) {
      if (p.ts > time_ms)
        break;
      if (!fwd_have_key_ && !p.key)
        continue;
      fwd_have_key_ = true;
      last_fed_ms_ = p.ts;
      Decode(p.data->data(), p.data->dataSize(), p.ts, p.codec, p.key, frames);
    }
    for (auto& f : frames)
      if (f->timestamp_ms <= time_ms)
        last_le = f;
    tm.decoded = static_cast<int>(frames.size());
  }
  tm.decode = MsSince(t0);
  t0 = Clock::now();

  // 2) Continue with GetNextData from a reader positioned by Seek(Next) (Seek(Prev) followed by
  //    GetNextData returns older data once the current GOP ends - see the reader tests).
  if (!SeekReader(fwd_reader_, time_ms, true)) {
    if (!last_le) {
      SetStatus("no recording near " + FormatLocal(time_ms));
      return false;
    }
    fwd_reader_.reset();
  }
  tm.seek_next = MsSince(t0);
  t0 = Clock::now();
  for (int i = 0; fwd_reader_ && i < kMaxReadsToTarget; ++i) {
    {
      std::lock_guard<std::mutex> lock(mtx_);
      if (quit_)
        break;
    }
    if (!ReadForward())
      break;  // end of data
    while (!carry_.empty() && carry_.front()->timestamp_ms <= time_ms) {
      last_le = carry_.front();
      carry_.pop_front();
    }
    if (!carry_.empty())
      break;
  }
  if (carry_.empty() && fwd_have_key_) {
    // Reading stopped (end of data) while a frame-threaded decoder still holds pictures.
    std::vector<YuvFramePtr> rest;
    decoder_.Drain(rest);
    need_begin_ = true;
    fwd_have_key_ = false;  // the decoder was flushed: continue from the next I-frame
    for (auto& f : rest) {
      if (f->timestamp_ms <= time_ms)
        last_le = f;
      else
        carry_.push_back(std::move(f));
    }
  }
  tm.read_next = MsSince(t0);
  tm.total = MsSince(t_start);
  {
    std::lock_guard<std::mutex> lock(mtx_);
    stats_.last_seek = tm;
  }
  if (at_or_before)
    *at_or_before = last_le;
  fwd_ready_ = fwd_reader_ && (last_le != nullptr || !carry_.empty());
  fwd_anchor_ms_ = last_le ? last_le->timestamp_ms : time_ms;
  return last_le != nullptr || !carry_.empty();
}

bool ArchivePlayer::PrepareReverse(uint64_t time_ms) {
  rev_ready_ = false;
  rev_buffer_.clear();
  rev_bytes_ = 0;
  // Frames of the current GOP before `time_ms` (the frame at time_ms is already on screen);
  // rev_reader_ is then used for GetPrevData.
  std::vector<Packet> gop;
  if (!FetchGop(rev_reader_, time_ms, gop)) {
    SetStatus("no recording near " + FormatLocal(time_ms));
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
  std::sort(frames.begin(), frames.end(), [](const auto& a, const auto& b) { return a->timestamp_ms > b->timestamp_ms; });
  for (auto& f : frames) {
    rev_bytes_ += f->Bytes();
    rev_buffer_.push_back(std::move(f));
  }
  rev_lowest_ms_ = gop.front().ts;
  rev_anchor_ms_ = time_ms;
  rev_ready_ = true;
  return true;
}

bool ArchivePlayer::LoadPreviousGop() {
  if (rev_bytes_ > kMaxReverseBytes)
    return !rev_buffer_.empty();
  ArchiveManager* am = AcquireArchiveManagerFor(cfg_);
  std::vector<Packet> pkts;
  // GetPrevData returns a whole GOP; skip anything not older than what is already decoded
  // (a call may return the GOP we started in).
  for (int attempt = 0; attempt < 4 && pkts.empty(); ++attempt) {
    const auto t0 = Clock::now();
    std::shared_ptr<BaseBuffer> buf = am->GetPrevData(rev_reader_, kArchiveTypeFrameVideo);
    {
      std::lock_guard<std::mutex> lock(mtx_);
      ++stats_.prev_calls;
      Average(stats_.avg_prev_ms, stats_.prev_calls, MsSince(t0));
    }
    if (!buf)
      break;  // null: start of data, or the GetPrevData stop described below
    std::vector<std::shared_ptr<StreamBuffer>> list;
    if (auto chunk = std::dynamic_pointer_cast<ArchiveChunkBuffer>(buf)) {
      for (auto b = chunk->PopQueue(); b != nullptr; b = chunk->PopQueue())
        list.push_back(b);
    } else if (auto sb = std::dynamic_pointer_cast<StreamBuffer>(buf)) {
      list.push_back(sb);
    }
    for (const auto& sb : list) {
      auto vd = std::dynamic_pointer_cast<VideoData>(sb);
      if (!vd || !vd->buffer || sb->timestamp_msec >= rev_lowest_ms_)
        continue;
      pkts.push_back({sb->timestamp_msec, vd->archive_header.frameType == Pnx::Media::VideoFrameType::I_FRAME, vd->archive_header.codecType,
                      vd->buffer});
    }
  }
  if (pkts.empty() && rev_lowest_ms_ > 1) {
    // GetPrevData returned null although older data exists (it stops after one GOP when the walk
    // started at a GOP boundary - see the reader tests). Fall back to Seek + GetStreamGop just
    // before the oldest frame already decoded.
    std::vector<Packet> gop;
    if (FetchGop(rev_reader_, rev_lowest_ms_ - 1, gop)) {
      for (auto& p : gop)
        if (p.ts < rev_lowest_ms_)
          pkts.push_back(std::move(p));
      if (!pkts.empty()) {
        std::lock_guard<std::mutex> lock(mtx_);
        ++stats_.prev_fallbacks;
      }
    }
  }
  if (pkts.empty())
    return false;  // start of data
  std::sort(pkts.begin(), pkts.end(), [](const Packet& a, const Packet& b) { return a.ts < b.ts; });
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
  std::sort(frames.begin(), frames.end(), [](const auto& a, const auto& b) { return a->timestamp_ms > b->timestamp_ms; });
  for (auto& f : frames) {
    rev_bytes_ += f->Bytes();
    rev_buffer_.push_back(std::move(f));
  }
  std::lock_guard<std::mutex> lock(mtx_);
  stats_.reverse_buffered = rev_buffer_.size();
  stats_.reverse_buffered_mb = rev_bytes_ >> 20;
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
  auto interrupted = [&] {  // a command (pause, peek, ...) or shutdown is waiting
    std::lock_guard<std::mutex> lock(mtx_);
    return quit_ || !cmds_.empty();
  };
  if (!reverse) {
    while (carry_.empty()) {
      if (interrupted())
        return true;
      if (!ReadForward()) {
        // End of data: a frame-threaded decoder still holds the last pictures.
        std::vector<YuvFramePtr> rest;
        decoder_.Drain(rest);
        need_begin_ = true;
        fwd_ready_ = false;
        for (auto& f : rest)
          carry_.push_back(std::move(f));
        if (carry_.empty())
          return false;
        break;
      }
    }
    YuvFramePtr f = carry_.front();
    carry_.pop_front();
    {
      std::lock_guard<std::mutex> lock(mtx_);
      if (f->timestamp_ms < fwd_anchor_ms_)
        ++stats_.ts_regressions;
      else if (fwd_anchor_ms_ && f->timestamp_ms - fwd_anchor_ms_ > 1000)
        ++stats_.gaps;
    }
    fwd_anchor_ms_ = f->timestamp_ms;
    Emit(f, false, play_generation_);
    return true;
  }
  while (rev_buffer_.empty()) {
    if (interrupted())
      return true;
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
        if (SeekReader(probe, NowEpochMs(), false)) {
          if (auto gop = AcquireArchiveManagerFor(cfg_)->GetStreamGop(kArchiveChunkReadFull, probe))
            end = std::max(end, static_cast<uint64_t>(gop->GetChunkEndTime()));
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
      if (!f && !carry_.empty()) {  // requested time before the first frame: show the first one
        f = carry_.front();
        carry_.pop_front();
      }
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
        SetStatus("playing");
      } else {
        if (!rev_ready_ || rev_anchor_ms_ != anchor)
          PrepareReverse(anchor);
        set_state(rev_ready_ ? PlayState::Reverse : PlayState::Ended);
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
        while (fwd_ready_ && carry_.empty()) {
          if (!ReadForward())
            break;
        }
        if (!carry_.empty()) {
          f = carry_.front();
          carry_.pop_front();
          fwd_anchor_ms_ = f->timestamp_ms;
        }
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
      } else {
        SetStatus(c.forward ? "end of data" : "start of data");
      }
      return;
    }
  }
}

}  // namespace tester
