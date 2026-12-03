#include "widgets/playback_view.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include <fstream>

#include "blaze_logger.h"
#include "tester/settings.h"
#include "tester/time_util.h"
#include "widgets/ui_util.h"

namespace {
constexpr double kSpeeds[] = {0.125, 0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0};
constexpr int kSpeedCount = static_cast<int>(sizeof(kSpeeds) / sizeof(kSpeeds[0]));
const char* kSpeedLabels[] = {"1/8x", "1/4x", "1/2x", "1x", "2x", "4x", "8x", "16x"};
enum class TransportIcon { Play, Reverse, Pause };

// Transport button with a vector icon (no font glyphs needed). `on` highlights the running direction.
bool IconButton(const char* id, TransportIcon icon, bool on) {
  const float h = ImGui::GetFrameHeight();
  const ImVec2 size(h * 1.6f, h);
  if (on) {
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(28, 110, 90, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(36, 140, 112, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(44, 160, 128, 255));
  }
  const bool pressed = ImGui::Button(id, size);
  if (on)
    ImGui::PopStyleColor(3);
  const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
  const float r = h * 0.28f;  // icon half size
  const ImU32 col = ImGui::GetColorU32(ImGuiCol_Text);  // dimmed automatically when disabled
  ImDrawList* dl = ImGui::GetWindowDrawList();
  switch (icon) {
    case TransportIcon::Play:  // optical centre: shift right a little
      dl->AddTriangleFilled(ImVec2(c.x - r * 0.75f, c.y - r), ImVec2(c.x - r * 0.75f, c.y + r), ImVec2(c.x + r, c.y), col);
      break;
    case TransportIcon::Reverse:
      dl->AddTriangleFilled(ImVec2(c.x + r * 0.75f, c.y - r), ImVec2(c.x - r, c.y), ImVec2(c.x + r * 0.75f, c.y + r), col);
      break;
    case TransportIcon::Pause: {
      const float w = r * 0.55f, gap = r * 0.35f;
      dl->AddRectFilled(ImVec2(c.x - gap - w, c.y - r), ImVec2(c.x - gap, c.y + r), col, 1.5f);
      dl->AddRectFilled(ImVec2(c.x + gap, c.y - r), ImVec2(c.x + gap + w, c.y + r), col, 1.5f);
      break;
    }
  }
  return pressed;
}

constexpr size_t kMaxLabelledBoxes = 16;  // more boxes than this: label only the one under the mouse
constexpr double kGapJumpMs = 2000;  // a recording gap larger than this is skipped instantly (both directions)

std::string TimeAndEpoch(uint64_t ms) { return tester::FormatLocal(ms) + " | " + std::to_string(ms); }
}  // namespace

PlaybackView::~PlaybackView() { Shutdown(); }

void PlaybackView::Shutdown() { player_.reset(); }

void PlaybackView::Sync(const tester::ReaderConfig& cfg, bool hw_decode, ID3D11Device* device) {
  const std::string key = cfg.base_directory + "|" + tester::JoinList(cfg.drives) + "|" + cfg.channel_id + "|" + std::to_string(cfg.profile) +
                          "|" + (hw_decode ? "hw" : "sw");
  if (player_ && key == config_key_)
    return;
  if (!player_)
    player_ = std::make_unique<tester::ArchivePlayer>();
  player_->Configure(cfg, hw_decode ? tester::DecodeMode::Hardware : tester::DecodeMode::Software, device);
  config_key_ = key;
  mode_ = Mode::Paused;
  meta_.clear();
}

void PlaybackView::RefreshTimeline() {
  if (player_)
    player_->RefreshTimeline();
}

void PlaybackView::Deactivate() {
  if (mode_ != Mode::Paused)
    Pause();
  active_ = false;
}

double PlaybackView::Speed() const { return kSpeeds[std::clamp(speed_index_, 0, kSpeedCount - 1)]; }

double PlaybackView::MediaNow() const {
  const double elapsed = std::chrono::duration<double, std::milli>(Clock::now() - anchor_wall_).count();
  const double dir = mode_ == Mode::Reverse ? -1.0 : 1.0;
  return anchor_media_ms_ + dir * elapsed * Speed();
}

void PlaybackView::Reanchor(double media_ms) {
  anchor_media_ms_ = media_ms;
  anchor_wall_ = Clock::now();
}

void PlaybackView::StartPlay(Mode m) {
  if (!player_ || shown_ms_ == 0)
    return;
  player_->SetSpeed(Speed());
  player_->Play(m == Mode::Forward, shown_ms_);
  mode_ = m;
  active_ = true;
  Reanchor(static_cast<double>(shown_ms_));
  stat_wall_ = Clock::now();
  stat_presented_ = presented_;
  stat_media_ = shown_ms_;
}

void PlaybackView::Pause() {
  if (player_)
    player_->Pause(shown_ms_);
  mode_ = Mode::Paused;
}

void PlaybackView::Step(bool forward) {
  if (!player_ || shown_ms_ == 0)
    return;
  mode_ = Mode::Paused;
  active_ = true;
  player_->Step(forward, shown_ms_);
}

void PlaybackView::Present(const tester::YuvFramePtr& f, ID3D11Device* device, ID3D11DeviceContext* context) {
  std::string err;
  if (!converter_.ConvertFrame(device, context, *f, err))
    return;
  if (shown_ms_ != f->timestamp_ms)
    ++cursor_version_;
  shown_ms_ = f->timestamp_ms;
  shown_w_ = f->width;
  shown_h_ = f->height;
  shown_hw_ = f->hardware;
  shown_p010_ = f->p010;
  active_ = true;
  ++presented_;
}

void PlaybackView::Update(ID3D11Device* device, ID3D11DeviceContext* context) {
  if (!player_)
    return;
  for (auto& m : player_->TakeMeta())
    meta_.push_back(std::move(m));
  while (meta_.size() > 6000)
    meta_.pop_front();

  if (mode_ == Mode::Paused) {
    // Peek / step results are shown at once; anything else is stale.
    while (auto f = player_->Front()) {
      player_->PopFront();
      if (!f->immediate)
        continue;
      Present(f->frame, device, context);
      scrub_pending_ = false;
      if (peek_pending_) {
        peek_pending_ = false;
        last_peek_ui_ms_ = std::chrono::duration<double, std::milli>(Clock::now() - peek_requested_).count();
        last_peek_player_ = player_->Stats().last_seek;
        const auto& s = last_peek_player_;
        BLAZE_LOG_INFO("[Timeline] peek {} -> shown {} in {:.0f} ms (player {:.0f} ms: Seek+GetStreamGop {:.0f}, decode {:.0f} ({} frames))",
                       peek_target_, shown_ms_, last_peek_ui_ms_, s.total, s.seek_gop, s.decode, s.decoded);
      }
    }
    return;
  }

  const bool forward = mode_ == Mode::Forward;
  double now = MediaNow();
  tester::YuvFramePtr due;
  while (auto f = player_->Front()) {
    const double ts = static_cast<double>(f->frame->timestamp_ms);
    if (f->immediate) {
      player_->PopFront();
      due = f->frame;
      continue;
    }
    // Recording gap (either direction): jump over it instead of waiting in real time. Without this,
    // reverse playback stopped at a gap: the clock was held at the shown frame (below) and never
    // reached the older frame on the other side.
    const double gap = forward ? ts - static_cast<double>(shown_ms_) : static_cast<double>(shown_ms_) - ts;
    const bool before_due = forward ? now < ts : now > ts;
    if (gap > kGapJumpMs && before_due) {
      Reanchor(ts);
      now = ts;
    }
    const bool is_due = forward ? ts <= now : ts >= now;
    if (!is_due)
      break;
    if (due)
      ++skipped_presents_;
    due = f->frame;
    player_->PopFront();
  }
  if (due) {
    Present(due, device, context);
  } else {
    // Decoder behind the clock: hold the clock at the shown frame instead of racing ahead.
    const double lag = forward ? now - static_cast<double>(shown_ms_) : static_cast<double>(shown_ms_) - now;
    if (lag > 250.0 * Speed())
      Reanchor(static_cast<double>(shown_ms_));
    if (player_->State() == tester::PlayState::Ended && !player_->Front())
      mode_ = Mode::Paused;
  }

  const double wall = std::chrono::duration<double>(Clock::now() - stat_wall_).count();
  if (wall >= 1.0) {
    fps_ = static_cast<double>(presented_ - stat_presented_) / wall;
    effective_speed_ = std::abs(static_cast<double>(shown_ms_) - static_cast<double>(stat_media_)) / 1000.0 / wall;
    stat_wall_ = Clock::now();
    stat_presented_ = presented_;
    stat_media_ = shown_ms_;
  }
}

std::string PlaybackView::PictureInfo() const {
  char buf[200];
  snprintf(buf, sizeof(buf), "playback | %dx%d | %s | %s", shown_w_, shown_h_, shown_p010_ ? "P010" : "NV12",
           shown_hw_ ? "HW decode (D3D11VA) -> GPU convert" : "SW decode -> GPU convert");
  return buf;
}

void PlaybackView::DrawPicture(ImVec2 size, bool fit) {
  if (!converter_.Valid())
    return;
  ImVec2 img(static_cast<float>(converter_.Width()), static_cast<float>(converter_.Height()));
  if (fit && img.x > 0 && img.y > 0 && size.x > 0 && size.y > 0) {
    const float s = std::min(size.x / img.x, size.y / img.y);
    img = ImVec2(img.x * s, img.y * s);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (size.x - img.x) * 0.5f);
  }
  ImGui::Image(reinterpret_cast<ImTextureID>(converter_.Srv()), img);
  if (!show_boxes_ || meta_.empty())
    return;

  // Metadata of the shown frame, per source (analytics and server motion detection are separate
  // streams in one recording): latest metadata at or slightly after it, not older than 1 s.
  std::vector<const tester::MetaFrame*> frames;
  for (auto it = meta_.rbegin(); it != meta_.rend(); ++it) {
    if (it->timestamp_ms > shown_ms_ + 50 || it->timestamp_ms + 1000 < shown_ms_)
      continue;
    const bool seen = std::any_of(frames.begin(), frames.end(), [&](const tester::MetaFrame* f) { return f->source == it->source; });
    if (!seen)
      frames.push_back(&*it);
  }
  if (frames.empty())
    return;
  const ImVec2 p0 = ImGui::GetItemRectMin(), p1 = ImGui::GetItemRectMax();
  const float w = p1.x - p0.x, h = p1.y - p0.y;
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  const bool picture_hovered = ImGui::IsItemHovered();
  size_t total = 0;
  for (const auto* f : frames)
    total += f->boxes.size();
  // Many objects: labels would cover each other, so only the box under the mouse is labelled.
  const bool all_labels = total <= kMaxLabelledBoxes;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  auto label_of = [](const tester::MetaBox& b, const std::string& source) {
    std::string label = b.type.empty() ? (source.empty() ? "#" : source + " #") + b.object_id : b.type + " #" + b.object_id;
    if (b.likelihood >= 0)
      label += " " + std::to_string(static_cast<int>(b.likelihood * 100)) + "%";
    return label;
  };
  const tester::MetaBox* hovered = nullptr;
  const tester::MetaFrame* hovered_frame = nullptr;
  float hovered_area = 0;
  for (const auto* f : frames) {
    const bool motion = !f->source.empty();
    const ImU32 color = motion ? IM_COL32(0, 220, 255, 220) : IM_COL32(255, 210, 0, 230);
    for (const auto& b : f->boxes) {
      const ImVec2 a(p0.x + b.left * w, p0.y + b.top * h), c(p0.x + b.right * w, p0.y + b.bottom * h);
      dl->AddRect(a, c, color, 0.0f, 0, motion ? 1.5f : 2.0f);
      if (all_labels && !motion)
        dl->AddText(ImVec2(a.x + 2, a.y - ImGui::GetTextLineHeight() - 1), color, label_of(b, f->source).c_str());
      const float area = (c.x - a.x) * (c.y - a.y);
      if (picture_hovered && mouse.x >= a.x && mouse.x <= c.x && mouse.y >= a.y && mouse.y <= c.y && (!hovered || area < hovered_area)) {
        hovered = &b;
        hovered_frame = f;
        hovered_area = area;
      }
    }
  }
  if (hovered) {  // smallest box under the mouse
    const ImVec2 a(p0.x + hovered->left * w, p0.y + hovered->top * h), c(p0.x + hovered->right * w, p0.y + hovered->bottom * h);
    dl->AddRect(a, c, IM_COL32(255, 255, 255, 255), 0.0f, 0, 2.5f);
    ImGui::SetTooltip("%s\n%s", label_of(*hovered, hovered_frame->source).c_str(),
                      hovered_frame->source.empty() ? "analytics" : hovered_frame->source.c_str());
  }
  // Summary, top-left of the picture.
  std::string summary;
  for (const auto* f : frames)
    summary += (summary.empty() ? "" : " | ") + (f->source.empty() ? std::string("analytics") : f->source) + " " + std::to_string(f->boxes.size());
  if (!all_labels)
    summary += "  (labels on hover)";
  dl->AddRectFilled(ImVec2(p0.x, p0.y), ImVec2(p0.x + ImGui::CalcTextSize(summary.c_str()).x + 8, p0.y + ImGui::GetTextLineHeight() + 4),
                    IM_COL32(0, 0, 0, 160));
  dl->AddText(ImVec2(p0.x + 4, p0.y + 2), IM_COL32(255, 255, 255, 230), summary.c_str());
}

float PlaybackView::ControlsHeight() const {
  const ImGuiStyle& st = ImGui::GetStyle();
  float h = ImGui::GetFrameHeightWithSpacing() * 2.0f + ImGui::GetTextLineHeightWithSpacing() + st.ItemSpacing.y;  // transport + timeline + labels
  h += ImGui::GetFrameHeightWithSpacing();                                                                         // stats header
  if (show_stats_)
    h += ImGui::GetTextLineHeightWithSpacing() * 8.0f;
  return h;
}

void PlaybackView::DrawControls() {
  ImGui::Separator();
  if (!player_) {
    ImGui::TextDisabled("Timeline: set up 'Archive Reader' and press 'Timeline 갱신'.");
    return;
  }
  const bool can_play = shown_ms_ != 0;
  {
    ui::DisabledScope d(!can_play);
    const bool rev = mode_ == Mode::Reverse, fwd = mode_ == Mode::Forward;
    if (IconButton("##reverse", rev ? TransportIcon::Pause : TransportIcon::Reverse, rev))
      rev ? Pause() : StartPlay(Mode::Reverse);
    ImGui::SetItemTooltip(rev ? "Pause" : "Reverse playback: GetPrevData returns a whole GOP, decoded in one pass and shown newest first");
    ImGui::SameLine();
    if (IconButton("##play", fwd ? TransportIcon::Pause : TransportIcon::Play, fwd))
      fwd ? Pause() : StartPlay(Mode::Forward);
    ImGui::SetItemTooltip(fwd ? "Pause" : "Play: GetNextData one call at a time, every frame decoded once");
    ImGui::SameLine();
    if (ImGui::Button("|< -1"))
      Step(false);
    ImGui::SetItemTooltip("Previous frame");
    ImGui::SameLine();
    if (ImGui::Button("+1 >|"))
      Step(true);
    ImGui::SetItemTooltip("Next frame");
  }
  ImGui::SameLine();
  ImGui::TextDisabled("|");
  ImGui::SameLine();
  if (ImGui::Button("-") && speed_index_ > 0) {
    const double now = mode_ == Mode::Paused ? static_cast<double>(shown_ms_) : MediaNow();
    --speed_index_;
    Reanchor(now);
    player_->SetSpeed(Speed());
  }
  ImGui::SetItemTooltip("Slower");
  ImGui::SameLine();
  ImGui::Text("%5s", kSpeedLabels[speed_index_]);
  ImGui::SameLine();
  if (ImGui::Button("+") && speed_index_ < kSpeedCount - 1) {
    const double now = mode_ == Mode::Paused ? static_cast<double>(shown_ms_) : MediaNow();
    ++speed_index_;
    Reanchor(now);
    player_->SetSpeed(Speed());
  }
  ImGui::SetItemTooltip("Faster");
  ImGui::SameLine();
  ImGui::Checkbox("Meta boxes", &show_boxes_);
  ImGui::SameLine();
  if (shown_ms_)
    ImGui::Text("%s", TimeAndEpoch(shown_ms_).c_str());
  else
    ImGui::TextDisabled("click the timeline to pick a position");
  if (mode_ != Mode::Paused && effective_speed_ > 0 && effective_speed_ < Speed() * 0.9) {
    ImGui::SameLine();
    ImGui::TextColored(ui::ColorWarn(), "(actual %.2fx)", effective_speed_);
  }
  ImGui::SameLine();
  if (peek_pending_)
    ImGui::TextColored(ui::ColorWarn(), "loading... %.0f ms", std::chrono::duration<double, std::milli>(Clock::now() - peek_requested_).count());
  else if (last_peek_ui_ms_ >= 0)
    ImGui::TextDisabled("peek %.0f ms (player %.0f ms)", last_peek_ui_ms_, last_peek_player_.total);

  DrawTimeline();
  DrawStats();
}

void PlaybackView::DrawTimeline() {
  const tester::TimelineRange tl = player_->Timeline();
  const float width = ImGui::GetContentRegionAvail().x;
  const float height = ImGui::GetFrameHeight();
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("##timeline", ImVec2(std::max(width, 10.0f), height));
  const bool hovered = ImGui::IsItemHovered();
  const bool active = ImGui::IsItemActive();
  tl_min_ = ImGui::GetItemRectMin();
  tl_max_ = ImGui::GetItemRectMax();
  timeline_active_ = active;
  const ImVec2 p1(p0.x + width, p0.y + height);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p0, p1, ImGui::GetColorU32(ImGuiCol_FrameBg), 3.0f);

  if (!tl.valid) {
    const char* text = tl.message.empty() ? "Archive Reader > 'Timeline 갱신' to load the recorded range" : tl.message.c_str();
    dl->AddText(ImVec2(p0.x + 8, p0.y + (height - ImGui::GetTextLineHeight()) * 0.5f), ImGui::GetColorU32(ImGuiCol_TextDisabled), text);
    ImGui::Dummy(ImVec2(0, ImGui::GetTextLineHeight()));
    return;
  }
  const double span = static_cast<double>(std::max<uint64_t>(tl.end_ms - tl.begin_ms, 1));
  auto to_x = [&](uint64_t ms) {
    return p0.x + static_cast<float>((static_cast<double>(std::clamp(ms, tl.begin_ms, tl.end_ms) - tl.begin_ms) / span) * width);
  };
  auto to_ms = [&](float x) {
    const double r = std::clamp(static_cast<double>((x - p0.x) / std::max(width, 1.0f)), 0.0, 1.0);
    return tl.begin_ms + static_cast<uint64_t>(r * span);
  };
  // The whole range is drawn as recorded (gaps are not resolved).
  dl->AddRectFilled(ImVec2(p0.x, p0.y + 3), ImVec2(p1.x, p1.y - 3), IM_COL32(60, 140, 95, 255), 2.0f);

  // The marker moves to the selected time at once; it snaps to the shown frame when that arrives
  // (the nearest recording when there is no data at the selected time).
  const uint64_t marker_ms = peek_pending_ ? peek_target_ : shown_ms_;
  if (marker_ms >= tl.begin_ms && marker_ms <= tl.end_ms) {
    const float x = to_x(marker_ms);
    dl->AddLine(ImVec2(x, p0.y - 2), ImVec2(x, p1.y + 2), IM_COL32(255, 255, 255, 255), 2.0f);
    dl->AddTriangleFilled(ImVec2(x - 5, p0.y - 6), ImVec2(x + 5, p0.y - 6), ImVec2(x, p0.y), IM_COL32(255, 255, 255, 255));
  }

  const float mx = ImGui::GetIO().MousePos.x;
  if (active) {
    dragging_ = true;
    drag_ms_ = to_ms(mx);
    // Live scrubbing: the next position is requested once the previous one is on screen (or the
    // player finished it without a frame). A newer request would discard the one in flight, and a
    // far jump opens a new file (a few hundred ms cold), so superseding would show nothing at all.
    const bool in_flight = scrub_pending_ && (!player_->Idle() || player_->Front());
    const double ms_per_px = span / std::max(width, 1.0f);
    if (!in_flight && (scrub_sent_ms_ == 0 || std::abs(static_cast<double>(drag_ms_) - static_cast<double>(scrub_sent_ms_)) >= ms_per_px))
      RequestScrub(drag_ms_);
    const float x = to_x(drag_ms_);
    dl->AddLine(ImVec2(x, p0.y - 2), ImVec2(x, p1.y + 2), IM_COL32(255, 210, 0, 255), 2.0f);
    ImGui::BeginTooltip();
    ImGui::Text("%s", tester::FormatLocal(drag_ms_).c_str());
    ImGui::Text("epoch %llu", static_cast<unsigned long long>(drag_ms_));
    ImGui::TextDisabled("UTC %s", tester::FormatUtc(drag_ms_).c_str());
    ImGui::EndTooltip();
  } else if (hovered) {
    const uint64_t ms = to_ms(mx);
    ImGui::SetTooltip("%s\nepoch %llu\nclick or drag to move", tester::FormatLocal(ms).c_str(), static_cast<unsigned long long>(ms));
  }
  if (dragging_ && ImGui::IsItemDeactivated()) {
    // Release: move the peek position (nearest recording when there is no data at that time).
    dragging_ = false;
    scrub_sent_ms_ = 0;
    scrub_pending_ = false;
    RequestPeek(drag_ms_);
  }

  // Range labels.
  const std::string left = tester::FormatLocal(tl.begin_ms), right = tester::FormatLocal(tl.end_ms);
  ImGui::TextDisabled("%s", left.c_str());
  const float rw = ImGui::CalcTextSize(right.c_str()).x;
  ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - rw));
  ImGui::TextDisabled("%s", right.c_str());
}

void PlaybackView::DrawStats() {
  show_stats_ = ImGui::CollapsingHeader("Playback stats");
  if (!show_stats_)
    return;
  const tester::PlayerStats st = player_->Stats();
  const char* mode = mode_ == Mode::Forward ? "forward" : mode_ == Mode::Reverse ? "reverse" : "paused";
  ImGui::Text("%s %s | presented %.1f fps | actual speed %.2fx | shown %llu, not shown %llu (UI slower than stream)", mode, kSpeedLabels[speed_index_],
              fps_, effective_speed_, static_cast<unsigned long long>(presented_), static_cast<unsigned long long>(skipped_presents_));
  ImGui::Text("GetNextData %llu calls, avg %.2f ms | GetPrevData %llu calls, avg %.2f ms", static_cast<unsigned long long>(st.next_calls),
              st.avg_next_ms, static_cast<unsigned long long>(st.prev_calls), st.avg_prev_ms);
  ImGui::Text("decoded %llu frames, avg %.2f ms/frame (codec %.2f, GPU->CPU %.2f, copy %.2f) | high speed: %llu decoded but not copied | "
              "metadata parse %.2f ms | %s%s",
              static_cast<unsigned long long>(st.frames_decoded + st.frames_not_output), st.avg_decode_ms, st.avg_codec_ms, st.avg_transfer_ms,
              st.avg_copy_ms, static_cast<unsigned long long>(st.frames_not_output), st.avg_meta_parse_ms,
              st.hardware ? "HW (D3D11VA)" : "SW", st.fallback.empty() ? "" : (" - HW unavailable: " + st.fallback).c_str());
  ImGui::Text("reverse buffer %zu frames (%zu MB) | P-frames skipped before first I-frame %llu", st.reverse_buffered, st.reverse_buffered_mb,
              static_cast<unsigned long long>(st.skipped_until_key));
  // archive_manager findings: results against its read API contract (never worked around).
  auto u = [](uint64_t v) { return static_cast<unsigned long long>(v); };
  ImGui::TextColored(st.findings ? ui::ColorError() : ui::ColorDim(),
                     "archive_manager findings %llu: GetNextData out of order / repeated %llu | GetPrevData not older %llu, null too early %llu | "
                     "Seek(Prev) failed in range %llu | GOP without I-frame %llu, out of order %llu",
                     u(st.findings), u(st.ts_regressions), u(st.prev_regressions), u(st.prev_null_early), u(st.seek_failures), u(st.gop_without_key),
                     u(st.order_errors));
  if (!st.last_finding.empty())
    ImGui::TextColored(ui::ColorError(), "last: %s", st.last_finding.c_str());
  ImGui::TextDisabled("recording: gaps > 1 s %llu | frames with equal timestamps %llu", u(st.gaps), u(st.same_timestamps));
  ImGui::TextDisabled("player: %s", player_->Status().c_str());
}

void PlaybackView::SetCursor(uint64_t ms) {
  if (ms == 0 || ms == shown_ms_)
    return;
  if (mode_ != Mode::Paused)
    Pause();
  shown_ms_ = ms;  // the Frame Preview shows the record; Play / Step continue from here
  ++cursor_version_;
}

void PlaybackView::RequestScrub(uint64_t ms) {
  if (!player_)
    return;
  if (mode_ != Mode::Paused)
    Pause();
  active_ = true;
  scrub_pending_ = true;
  scrub_sent_ms_ = ms;
  player_->Scrub(ms);
}

void PlaybackView::RequestPeek(uint64_t ms) {
  if (!player_)
    return;
  if (mode_ != Mode::Paused)
    Pause();
  active_ = true;
  peek_pending_ = true;
  peek_target_ = ms;
  peek_requested_ = Clock::now();
  player_->Peek(ms);
}

bool PlaybackView::SelfTestStep(const std::string& out_path) {
  constexpr double kPositions[] = {0.10, 0.35, 0.50, 0.62};
  constexpr int kCount = static_cast<int>(sizeof(kPositions) / sizeof(kPositions[0]));
  auto waited = [&](double s) { return std::chrono::duration<double>(Clock::now() - selftest_wait_).count() > s; };
  auto finish = [&](const std::string& last) {
    selftest_report_ += last;
    std::ofstream(out_path) << selftest_report_;
    return true;
  };
  if (!player_)
    return false;  // waits for the Archive Reader panel to configure the player
  switch (selftest_state_) {
    case 0:
      player_->RefreshTimeline();
      selftest_wait_ = Clock::now();
      selftest_state_ = 1;
      return false;
    case 1: {
      const auto tl = player_->Timeline();
      if (tl.valid) {
        selftest_report_ += "timeline: " + tl.message + "\n";
        selftest_state_ = 2;
      } else if (waited(30)) {
        return finish("timeline not available: " + tl.message + "\n");
      }
      return false;
    }
    case 2: {
      if (selftest_index_ >= kCount) {
        SelfTestStats("idle + peeks");
        selftest_state_ = 10;
        return false;
      }
      const auto tl = player_->Timeline();
      const uint64_t ms = tl.begin_ms + static_cast<uint64_t>(kPositions[selftest_index_] * static_cast<double>(tl.end_ms - tl.begin_ms));
      RequestPeek(ms);
      selftest_wait_ = Clock::now();
      selftest_state_ = 3;
      return false;
    }
    case 3: {
      if (peek_pending_ && !waited(15))
        return false;
      char line[400];
      const auto& s = last_peek_player_;
      if (peek_pending_)
        snprintf(line, sizeof(line), "peek %d @ %s: NOT SHOWN after 15 s (player status: %s)\n", selftest_index_,
                 tester::FormatLocal(peek_target_).c_str(), player_->Status().c_str());
      else
        snprintf(line, sizeof(line),
                 "peek %d @ %s: click->shown %.0f ms | player %.0f ms (Seek+GetStreamGop %.0f, decode %.0f / %d frames)\n",
                 selftest_index_, tester::FormatLocal(peek_target_).c_str(), last_peek_ui_ms_, s.total, s.seek_gop, s.decode, s.decoded);
      selftest_report_ += line;
      peek_pending_ = false;
      ++selftest_index_;
      selftest_state_ = 2;
      return false;
    }
    // ---- real mouse drag on the timeline through ImGui's input queue
    case 10:
      if (tl_max_.x <= tl_min_.x)
        return finish("timeline not drawn (Frame Preview hidden?)\n");
      inj_pos_ = true;
      inj_pos_xy_ = ImVec2(tl_min_.x + (tl_max_.x - tl_min_.x) * 0.2f, (tl_min_.y + tl_max_.y) * 0.5f);
      selftest_state_ = 11;
      return false;
    case 11:
      inj_pos_ = true;  // keep the position (the backend may also report the real cursor)
      inj_button_ = 1;
      drag_mark_ = Clock::now();
      drag_frames_ = 0;
      selftest_state_ = 12;
      return false;
    case 12: {
      ++drag_frames_;
      inj_pos_ = true;
      if (!timeline_active_) {
        if (std::chrono::duration<double>(Clock::now() - drag_mark_).count() > 5)
          return finish("press never activated the timeline\n");
        return false;
      }
      char line[160];
      snprintf(line, sizeof(line), "press -> timeline active: %.0f ms, %d frames\n",
               std::chrono::duration<double, std::milli>(Clock::now() - drag_mark_).count(), drag_frames_);
      selftest_report_ += line;
      SelfTestStats("before drag");
      drag_frames_ = 0;
      drag_mark_ = Clock::now();
      drag_presented_ = presented_;
      selftest_state_ = 13;
      return false;
    }
    case 13: {
      constexpr int kMoveFrames = 60;
      ++drag_frames_;
      const float r = 0.2f + 0.5f * static_cast<float>(drag_frames_) / kMoveFrames;
      inj_pos_ = true;
      inj_pos_xy_ = ImVec2(tl_min_.x + (tl_max_.x - tl_min_.x) * r, (tl_min_.y + tl_max_.y) * 0.5f);
      if (drag_frames_ < kMoveFrames)
        return false;
      const double ms = std::chrono::duration<double, std::milli>(Clock::now() - drag_mark_).count();
      char line[160];
      snprintf(line, sizeof(line), "drag: %d mouse moves in %.0f ms (%.1f ms per UI frame), %llu pictures shown while dragging\n", kMoveFrames, ms,
               ms / kMoveFrames, static_cast<unsigned long long>(presented_ - drag_presented_));
      selftest_report_ += line;
      SelfTestStats("during drag");
      inj_pos_ = true;
      inj_button_ = 2;
      selftest_wait_ = Clock::now();
      selftest_state_ = 14;
      return false;
    }
    case 14: {
      if (!peek_pending_ && !waited(0.5))
        return false;  // the release has not reached the timeline yet
      if (peek_pending_ && !waited(15))
        return false;
      char line[200];
      snprintf(line, sizeof(line), "release -> shown: %s (%.0f ms, last peek %.0f ms)\n", peek_pending_ ? "NOT SHOWN" : "ok",
               std::chrono::duration<double, std::milli>(Clock::now() - selftest_wait_).count(), last_peek_ui_ms_);
      selftest_report_ += line;
      SelfTestStats("after release");
      // Optional: BLAZE_TESTER_SELFTEST_SPEED=<index into kSpeeds, 7 = 16x> -> forward playback at that
      // speed for 6 s through the real UI path.
      if (char sp[8] = {}; GetEnvironmentVariableA("BLAZE_TESTER_SELFTEST_SPEED", sp, sizeof(sp)) > 0) {
        speed_index_ = std::clamp(std::atoi(sp), 0, kSpeedCount - 1);
        selftest_gap_start_ = shown_ms_;  // media position at the start
        selftest_presented_start_ = presented_;
        selftest_skipped_start_ = skipped_presents_;
        StartPlay(Mode::Forward);
        selftest_wait_ = Clock::now();
        selftest_state_ = 30;
        return false;
      }
      // Optional: BLAZE_TESTER_SELFTEST_GAP=<time a few seconds after a recording gap> -> reverse
      // playback from there must show a frame from before the gap.
      char gap[64] = {};
      if (GetEnvironmentVariableA("BLAZE_TESTER_SELFTEST_GAP", gap, sizeof(gap)) == 0)
        return finish("done\n");
      if (auto t = tester::ParseTime(gap)) {
        RequestPeek(*t);
        selftest_wait_ = Clock::now();
        selftest_state_ = 20;
        return false;
      }
      return finish("BLAZE_TESTER_SELFTEST_GAP: invalid time\ndone\n");
    }
    case 20:  // peek after the gap shown -> reverse
      if (peek_pending_) {
        if (waited(15))
          return finish("gap: peek NOT SHOWN\ndone\n");
        return false;
      }
      selftest_gap_start_ = shown_ms_;
      StartPlay(Mode::Reverse);
      selftest_wait_ = Clock::now();
      selftest_state_ = 21;
      return false;
    case 21: {
      const bool crossed = shown_ms_ + 5000 < selftest_gap_start_ && shown_ms_ != 0;
      // Frames right after the gap take a few seconds of real time at 1x: allow 20 s.
      if (!crossed && !waited(20) && mode_ == Mode::Reverse)
        return false;
      char line[240];
      snprintf(line, sizeof(line), "gap: reverse from %s -> shown %s after %.1f s: %s\n", tester::FormatLocal(selftest_gap_start_).c_str(),
               tester::FormatLocal(shown_ms_).c_str(), std::chrono::duration<double>(Clock::now() - selftest_wait_).count(),
               crossed ? "CROSSED" : "STUCK at the gap");
      selftest_report_ += line;
      Pause();
      selftest_wait_ = Clock::now();
      selftest_state_ = 22;
      return false;
    }
    case 22:  // a few frames for the Archive Reader 'Time' field to follow before the sync check
      return waited(0.3) ? finish("done\n") : false;
    case 30: {  // speed test running
      if (!waited(6) && mode_ == Mode::Forward)
        return false;
      const double wall = std::chrono::duration<double>(Clock::now() - selftest_wait_).count();
      const tester::PlayerStats st = player_->Stats();
      char line[400];
      snprintf(line, sizeof(line),
               "speed %s: media %.1fx over %.1f s (last 1 s window %.2fx) | shown %.0f/s, decoded-not-shown %llu | player: GetNextData %.2f ms, "
               "decode %.2f ms (codec %.2f, transfer %.2f, copy %.2f), %s\n",
               kSpeedLabels[speed_index_], (static_cast<double>(shown_ms_) - static_cast<double>(selftest_gap_start_)) / 1000.0 / wall, wall,
               effective_speed_, static_cast<double>(presented_ - selftest_presented_start_) / wall,
               static_cast<unsigned long long>(skipped_presents_ - selftest_skipped_start_), st.avg_next_ms, st.avg_decode_ms, st.avg_codec_ms,
               st.avg_transfer_ms, st.avg_copy_ms, st.hardware ? "HW" : "SW");
      selftest_report_ += line;
      SelfTestStats("speed test");
      Pause();
      selftest_wait_ = Clock::now();
      selftest_state_ = 22;
      return false;
    }
  }
  return true;
}

void PlaybackView::SelfTestInject() {
  ImGuiIO& io = ImGui::GetIO();
  if (inj_pos_)
    io.AddMousePosEvent(inj_pos_xy_.x, inj_pos_xy_.y);
  if (inj_button_)
    io.AddMouseButtonEvent(0, inj_button_ == 1);
  inj_pos_ = false;
  inj_button_ = 0;
}

void PlaybackView::SelfTestFrame(double interval_ms, double cpu_ms, const std::string& breakdown) {
  ++frames_;
  sum_interval_ += interval_ms;
  if (interval_ms > 40)
    ++slow_frames_;
  if (interval_ms > max_interval_) {
    max_interval_ = interval_ms;
    char b[96];
    snprintf(b, sizeof(b), "interval %.1f ms, App::Frame %.1f ms:", interval_ms, cpu_ms);
    slowest_ = b + breakdown;
  }
}

void PlaybackView::SelfTestStats(const char* phase) {
  char line[200];
  snprintf(line, sizeof(line), "  [%s] %d UI frames, avg %.1f ms, max %.1f ms, >40 ms: %d\n", phase, frames_,
           frames_ ? sum_interval_ / frames_ : 0.0, max_interval_, slow_frames_);
  selftest_report_ += line;
  selftest_report_ += "    slowest frame: " + slowest_ + "\n";
  frames_ = slow_frames_ = 0;
  sum_interval_ = max_interval_ = 0;
  slowest_.clear();
}
