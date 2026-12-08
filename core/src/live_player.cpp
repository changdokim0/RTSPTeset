#include "tester/live_player.h"

#include <algorithm>
#include <vector>

namespace tester {

namespace {
using Clock = std::chrono::steady_clock;
double MsSince(Clock::time_point t0) { return std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); }
}  // namespace

LivePlayer::LivePlayer() : thread_([this] { Run(); }) {}

LivePlayer::~LivePlayer() {
  std::shared_ptr<LiveFeed> feed;
  {
    std::lock_guard<std::mutex> lock(mtx_);
    quit_ = true;
    feed = feed_;
  }
  if (feed)
    feed->Close();  // wakes a Pop() in progress
  cv_.notify_all();
  if (thread_.joinable())
    thread_.join();
  if (own_device_)
    own_device_->Release();  // the decoder's FFmpeg context holds its own reference
}

void LivePlayer::SetMode(DecodeMode mode, ID3D11Device* ui_device) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (mode == mode_ && ui_device == ui_device_)
    return;
  mode_ = mode;
  ui_device_ = ui_device;
  mode_changed_ = true;
}

void LivePlayer::Attach(std::shared_ptr<LiveFeed> feed) {
  std::shared_ptr<LiveFeed> old;
  {
    std::lock_guard<std::mutex> lock(mtx_);
    old = std::move(feed_);
    feed_ = std::move(feed);
    ++generation_;
    out_.clear();
    stats_ = Stats{};
  }
  if (old)
    old->Close();
  cv_.notify_all();
}

std::optional<LivePlayer::Picture> LivePlayer::Take() {
  std::lock_guard<std::mutex> lock(mtx_);
  if (out_.empty())
    return std::nullopt;
  Picture p = std::move(out_.front());
  out_.pop_front();
  return p;
}

LivePlayer::Stats LivePlayer::GetStats() const {
  std::lock_guard<std::mutex> lock(mtx_);
  Stats s = stats_;
  if (feed_)
    s.feed = feed_->Stats();
  return s;
}

void LivePlayer::Run() {
  uint64_t seen_generation = 0;
  while (true) {
    std::shared_ptr<LiveFeed> feed;
    uint64_t generation = 0;
    {
      std::unique_lock<std::mutex> lock(mtx_);
      cv_.wait(lock, [this] { return quit_ || (feed_ && !feed_->Closed()); });
      if (quit_)
        return;
      feed = feed_;
      generation = generation_;
      if (generation != seen_generation) {
        seen_generation = generation;
        need_begin_ = true;  // another session: start over at its first key picture
      }
      if (mode_changed_) {
        mode_changed_ = false;
        need_begin_ = true;
        if (mode_ == DecodeMode::Hardware && (!own_device_ || own_device_for_ != ui_device_)) {
          if (own_device_)
            own_device_->Release();
          own_device_ = CreateDecodeDevice(ui_device_);
          own_device_for_ = ui_device_;
        }
        // Only if a separate device could not be created: the UI's (slower, but works).
        decoder_.SetMode(mode_, own_device_ ? own_device_ : ui_device_);
      }
    }
    // Short timeout: a mode change or another feed is picked up without waiting for a picture.
    if (std::optional<LiveFrame> f = feed->Pop(std::chrono::milliseconds(50)))
      Decode(*f, generation);
  }
}

void LivePlayer::Decode(const LiveFrame& f, uint64_t generation) {
  std::string err;
  if (f.key && (need_begin_ || !decoder_.IsOpen() || f.codec != decoder_.Codec())) {
    if (!decoder_.Begin(f.codec, err)) {
      std::lock_guard<std::mutex> lock(mtx_);
      stats_.status = "decoder: " + err;
      return;
    }
    need_begin_ = false;
  }
  if (need_begin_ || !decoder_.IsOpen())
    return;  // waiting for a key picture

  const auto t0 = Clock::now();
  std::vector<YuvFramePtr> pictures;
  const bool ok = decoder_.Push(f.data.data(), f.data.size(), static_cast<uint64_t>(std::max<int64_t>(f.media_ms, 0)), pictures, err);
  const double ms = MsSince(t0);

  std::lock_guard<std::mutex> lock(mtx_);
  if (generation != generation_)
    return;  // the viewer moved on while this picture was decoded
  if (!ok) {
    ++stats_.decode_errors;
    stats_.status = err;
    need_begin_ = true;  // resynchronize at the next key picture
  }
  for (auto& p : pictures) {
    ++stats_.decoded;
    stats_.avg_decode_ms += (ms - stats_.avg_decode_ms) / static_cast<double>(std::min<uint64_t>(stats_.decoded, 100));
    if (out_.size() >= kOutputQueue) {
      out_.pop_front();
      ++stats_.output_dropped;
    }
    out_.push_back({std::move(p), f.arrival});
  }
  stats_.hardware = decoder_.Hardware();
  stats_.fallback = decoder_.FallbackReason();
}

}  // namespace tester
