#include "tester/live_feed.h"

namespace tester {

Pnx::Media::VideoCodecType VideoCodecFromName(const std::string& name) {
  if (name == "H264")
    return Pnx::Media::VideoCodecType::H264;
  if (name == "H265" || name == "HEVC")
    return Pnx::Media::VideoCodecType::H265;
  if (name == "JPEG" || name == "MJPEG")
    return Pnx::Media::VideoCodecType::MJPEG;
  return Pnx::Media::VideoCodecType::Unknown;
}

// ---------------------------------------------------------------- LiveFrameAssembler

void LiveFrameAssembler::Reset(Pnx::Media::VideoCodecType codec, std::vector<uint8_t> extradata) {
  codec_ = codec;
  extradata_ = std::move(extradata);
  cur_.reset();
}

std::optional<LiveFrame> LiveFrameAssembler::Add(const uint8_t* data, size_t size, int64_t media_ms, bool key, bool starts_picture,
                                                 std::chrono::steady_clock::time_point arrival) {
  std::optional<LiveFrame> done;
  if (starts_picture)
    done = End();
  if (!data || size == 0)
    return done;
  if (!cur_) {
    cur_.emplace();
    cur_->media_ms = media_ms;
    cur_->arrival = arrival;
    cur_->codec = codec_;
  }
  cur_->key = cur_->key || key;
  cur_->data.insert(cur_->data.end(), data, data + size);
  return done;
}

std::optional<LiveFrame> LiveFrameAssembler::End() {
  if (!cur_ || cur_->data.empty()) {
    cur_.reset();
    return std::nullopt;
  }
  LiveFrame f = std::move(*cur_);
  cur_.reset();
  if (f.key && !extradata_.empty())
    f.data.insert(f.data.begin(), extradata_.begin(), extradata_.end());
  return f;
}

// ---------------------------------------------------------------- LiveFeed

void LiveFeed::Push(LiveFrame f) {
  {
    std::lock_guard<std::mutex> lock(mtx_);
    if (closed_)
      return;
    ++counters_.pushed;
    if (queue_.size() >= kCapacity) {
      counters_.dropped += queue_.size();
      queue_.clear();
      wait_key_ = true;
    }
    if (wait_key_ && !f.key) {
      ++counters_.dropped;
      return;
    }
    wait_key_ = false;
    queue_.push_back(std::move(f));
  }
  cv_.notify_one();
}

std::optional<LiveFrame> LiveFeed::Pop(std::chrono::milliseconds timeout) {
  std::unique_lock<std::mutex> lock(mtx_);
  if (!cv_.wait_for(lock, timeout, [this] { return closed_ || !queue_.empty(); }) || closed_)
    return std::nullopt;
  LiveFrame f = std::move(queue_.front());
  queue_.pop_front();
  return f;
}

void LiveFeed::Close() {
  {
    std::lock_guard<std::mutex> lock(mtx_);
    closed_ = true;
    queue_.clear();
  }
  cv_.notify_all();
}

bool LiveFeed::Closed() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return closed_;
}

LiveFeed::Counters LiveFeed::Stats() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return counters_;
}

}  // namespace tester
