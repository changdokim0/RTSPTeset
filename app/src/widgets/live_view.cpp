#include "widgets/live_view.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>

#include "widgets/ui_util.h"

LiveView::~LiveView() { Stop(); }

void LiveView::Start(std::shared_ptr<tester::LiveFeed> feed, std::string label) {
  if (feed_ && feed_ != feed)
    feed_->Close();
  if (!player_)
    player_ = std::make_unique<tester::LivePlayer>();
  feed_ = std::move(feed);
  label_ = std::move(label);
  player_->Attach(feed_);
  active_ = true;
  converter_.Release();  // no picture of the previous session
  pending_.clear();
  clock_started_ = have_shown_ = stalled_ = false;
  rate_ = 1.0;
  presented_ = skipped_ = stalls_ = stat_presented_ = 0;
  depth_ms_ = 0;
  latency_sum_ = depth_sum_ = 0;
  latency_n_ = depth_n_ = 0;
  shown_fps_ = shown_latency_ms_ = shown_depth_ms_ = 0;
  stat_wall_ = Clock::now();
}

void LiveView::Stop() {
  if (feed_)
    feed_->Close();
  feed_.reset();
  if (player_)
    player_->Attach(nullptr);
  pending_.clear();
  active_ = false;
}

void LiveView::Present(const tester::LivePlayer::Picture& p, ID3D11Device* device, ID3D11DeviceContext* context) {
  std::string err;
  if (!converter_.ConvertFrame(device, context, *p.frame, err))
    return;
  shown_ms_ = static_cast<double>(p.frame->timestamp_ms);
  have_shown_ = true;
  shown_w_ = p.frame->width;
  shown_h_ = p.frame->height;
  shown_hw_ = p.frame->hardware;
  shown_p010_ = p.frame->p010;
  latency_sum_ += std::chrono::duration<double, std::milli>(Clock::now() - p.arrival).count();
  ++latency_n_;
  ++presented_;
}

void LiveView::Update(ID3D11Device* device, ID3D11DeviceContext* context, bool hw_decode) {
  if (!player_ || !active_)
    return;
  player_->SetMode(hw_decode ? tester::DecodeMode::Hardware : tester::DecodeMode::Software, device);
  while (auto p = player_->Take())
    pending_.push_back(std::move(*p));

  const Clock::time_point now = Clock::now();
  const double dt = clock_started_ ? std::chrono::duration<double, std::milli>(now - last_update_).count() : 0.0;
  last_update_ = now;
  if (!clock_started_) {
    if (pending_.empty())
      return;
    clock_ms_ = static_cast<double>(pending_.front().frame->timestamp_ms) - kBufferMs;
    clock_started_ = true;
  } else {
    clock_ms_ += dt * rate_;
  }

  if (!pending_.empty()) {
    // Discontinuity (reconnect, RTP timestamp wrap): restart the clock at the next picture.
    const double front = static_cast<double>(pending_.front().frame->timestamp_ms);
    if (front + kJumpMs < clock_ms_ || front > clock_ms_ + kJumpMs || (have_shown_ && front + kJumpMs < shown_ms_))
      clock_ms_ = front - kBufferMs;
    // Too far behind (long stall): drop the backlog instead of taking seconds to catch up.
    const double newest = static_cast<double>(pending_.back().frame->timestamp_ms);
    if (newest - clock_ms_ > kMaxBehindMs)
      clock_ms_ = newest - kBufferMs;
  } else if (have_shown_ && clock_ms_ > shown_ms_ + kBufferMs) {
    // Stall: nothing new to show. Wait here, so the late pictures are paced when they come.
    clock_ms_ = shown_ms_ + kBufferMs;
    if (!stalled_) {
      stalled_ = true;
      ++stalls_;
    }
  }

  // The newest due picture is shown; older due ones are skipped (at most one per UI frame).
  const tester::LivePlayer::Picture* due = nullptr;
  size_t due_count = 0;
  for (const auto& p : pending_) {
    if (static_cast<double>(p.frame->timestamp_ms) > clock_ms_)
      break;
    due = &p;
    ++due_count;
  }
  if (due) {
    stalled_ = false;
    Present(*due, device, context);
    skipped_ += due_count - 1;
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(due_count));
  }

  // Latency that built up is caught up slowly (hysteresis between 1.5x and 2.5x the buffer).
  depth_ms_ = pending_.empty() ? 0.0 : static_cast<double>(pending_.back().frame->timestamp_ms) - clock_ms_;
  if (depth_ms_ > kBufferMs * 2.5)
    rate_ = kCatchUpRate;
  else if (depth_ms_ < kBufferMs * 1.5)
    rate_ = 1.0;
  depth_sum_ += depth_ms_;
  ++depth_n_;

  const double wall = std::chrono::duration<double>(now - stat_wall_).count();
  if (wall >= kStatSec) {
    shown_fps_ = static_cast<double>(presented_ - stat_presented_) / wall;
    shown_latency_ms_ = latency_n_ ? latency_sum_ / static_cast<double>(latency_n_) : 0.0;
    shown_depth_ms_ = depth_n_ ? depth_sum_ / static_cast<double>(depth_n_) : 0.0;
    latency_sum_ = depth_sum_ = 0;
    latency_n_ = depth_n_ = 0;
    stat_presented_ = presented_;
    stat_wall_ = now;
    player_stats_ = player_->GetStats();
  }
}

namespace {

// One stats field in a slot as wide as `widest` (or the text, if wider), so a value that changes
// width does not move the fields after it. `x` is the slot's start and becomes the next one's.
void StatField(float& x, bool first, const char* widest, const char* fmt, ...) {
  char buf[160];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  if (!first)
    ImGui::SameLine(x);
  ImGui::TextUnformatted(buf);
  x += std::max(ImGui::CalcTextSize(widest).x, ImGui::CalcTextSize(buf).x) + ImGui::GetStyle().ItemSpacing.x * 3;
}

}  // namespace

void LiveView::DrawInfo() const {
  const auto& s = player_stats_;
  ImGui::Text("live %s | %dx%d %s | %s%s%s", label_.c_str(), shown_w_, shown_h_, shown_p010_ ? "P010" : "NV12",
              shown_hw_ ? "HW decode (D3D11VA) -> GPU convert" : "SW decode -> GPU convert",
              s.fallback.empty() ? "" : " | HW not available: ", s.fallback.c_str());

  using ull = unsigned long long;
  float x = ImGui::GetCursorPosX();
  StatField(x, true, "shown 00.0 fps", "shown %.1f fps", shown_fps_);
  StatField(x, false, "latency 0000 ms", "latency %.0f ms", shown_latency_ms_);
  StatField(x, false, "buffer 0000 ms", "buffer %.0f ms", shown_depth_ms_);
  StatField(x, false, "decoded 0000000 (00.0 ms)", "decoded %llu (%.1f ms)", static_cast<ull>(s.decoded), s.avg_decode_ms);
  StatField(x, false, "dropped feed 0000, late 0000, skipped 0000", "dropped feed %llu, late %llu, skipped %llu",
            static_cast<ull>(s.feed.dropped), static_cast<ull>(s.output_dropped), static_cast<ull>(skipped_));
  StatField(x, false, "stalls 0000", "stalls %llu", static_cast<ull>(stalls_));
  // Last on the line: text that comes and goes moves nothing.
  if (rate_ > 1.0) {
    ImGui::SameLine(x);
    ImGui::TextColored(ui::ColorWarn(), "catching up");
    x += ImGui::CalcTextSize("catching up").x + ImGui::GetStyle().ItemSpacing.x * 3;
  }
  if (!s.status.empty()) {
    ImGui::SameLine(x);
    ImGui::TextUnformatted(s.status.c_str());
  }
}

void LiveView::DrawPicture(ImVec2 size, bool fit) {
  if (!converter_.Valid())
    return;
  ImVec2 img(static_cast<float>(converter_.Width()), static_cast<float>(converter_.Height()));
  if (fit && img.x > 0 && img.y > 0 && size.x > 0 && size.y > 0) {
    const float s = std::min(size.x / img.x, size.y / img.y);
    img = ImVec2(img.x * s, img.y * s);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (size.x - img.x) * 0.5f);
  }
  ImGui::Image(reinterpret_cast<ImTextureID>(converter_.Srv()), img);
}
