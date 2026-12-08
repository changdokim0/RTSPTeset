#include "widgets/frame_preview.h"

#include <algorithm>
#include <chrono>

#include "imgui.h"
#include "tester/archive_file.h"
#include "tester/time_util.h"
#include "widgets/live_view.h"
#include "widgets/playback_view.h"
#include "widgets/ui_util.h"

using tester::FrameRecord;

namespace {
const char kHwPipeline[] = "HW: D3D11VA decode -> GPU copy -> shader YUV->RGB (no CPU copy)";
const char kSwPipeline[] = "SW: CPU decode -> CPU YUV->RGB -> texture upload";
}  // namespace

FramePreview::FramePreview() : decoder_(std::make_unique<tester::FrameDecoder>()) {}
FramePreview::~FramePreview() = default;

void FramePreview::StartLive(std::shared_ptr<tester::LiveFeed> feed, const std::string& source, const std::string& label) {
  if (!live_) {
    if (feed)
      feed->Close();
    return;
  }
  if (playback_)
    playback_->Deactivate();  // the live picture replaces the playback picture
  playback_was_active_ = false;
  source_ = source;
  live_->Start(std::move(feed), label);
}

void FramePreview::StopLive() {
  if (live_)
    live_->Stop();
}

std::string FramePreview::Owner() const {
  if (live_ && live_->Running())
    return source_;
  if (playback_ && playback_->Active())
    return playback_owner_;
  return record_ ? source_ : std::string();
}

void FramePreview::Reset() {
  if (playback_)
    playback_->Deactivate();
  playback_was_active_ = false;
  StopLive();
  discard_running_ = task_.Busy();
  pending_.reset();
  last_job_.reset();
  source_.clear();
  record_.reset();
  payload_text_.clear();
  payload_pretty_.clear();
  payload_kind_ = tester::TextKind::Plain;
  hex_view_.SetData(nullptr, 0);
  status_.clear();
  status_kind_ = StatusKind::Info;
  pipeline_.clear();
  image_info_.clear();
  texture_.Release();
  converter_.Release();
  showing_gpu_ = false;
}

void FramePreview::Show(const std::string& source, const std::vector<FrameRecord>& records, size_t index) {
  if (playback_)
    playback_->Deactivate();  // a peeked record replaces the playback picture
  StopLive();                 // ... and the live picture
  if (index >= records.size())
    return;
  source_ = source;
  record_ = records[index];
  payload_text_ = record_->kind == tester::RecordKind::Meta ? tester::PayloadText(*record_) : std::string();
  payload_pretty_ = tester::PrettyFormat(payload_text_, &payload_kind_);
  hex_view_.SetData(tester::PayloadData(*record_), tester::PayloadSize(*record_));

  if (!record_->IsVideo())
    return;  // keep the last picture; details show the selected record

  Job job;
  job.record = index;
  job.codec = record_->codec;
  for (size_t i : tester::DecodeChain(records, index))
    job.chain.push_back(records[i]);
  if (job.chain.empty()) {
    status_kind_ = StatusKind::Error;
    status_ = "no I-frame before this frame in the current list - cannot decode";
    return;
  }
  if (!tester::FrameDecoder::IsSupported(job.codec)) {
    status_kind_ = StatusKind::Error;
    status_ = std::string("codec not supported by this FFmpeg build: ") + tester::CodecName(job.codec);
    return;
  }
  last_job_ = job;
  Request(std::move(job));
}

void FramePreview::Request(Job job) {
  job.hw = hw_mode_;
  job.device = device_;
  if (task_.Busy())
    pending_ = std::move(job);
  else
    Launch(std::move(job));
}

void FramePreview::Launch(Job job) {
  status_kind_ = StatusKind::Info;
  status_ = std::string("decoding ") + std::to_string(job.chain.size()) + " packet(s) [" + (job.hw ? "HW" : "SW") + "]...";
  tester::FrameDecoder* decoder = decoder_.get();
  task_.Start([decoder, job = std::move(job)]() {
    Output out;
    out.record = job.record;
    out.requested_hw = job.hw;
    out.chain_length = job.chain.size();
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<tester::PacketView> packets;
    packets.reserve(job.chain.size());
    for (const auto& r : job.chain)
      packets.push_back({tester::PayloadData(r), tester::PayloadSize(r)});
    try {
      decoder->SetMode(job.hw ? tester::DecodeMode::Hardware : tester::DecodeMode::Software, job.device);
      out.ok = decoder->DecodeChain(job.codec, packets, out.image, out.message);
    } catch (const std::exception& e) {  // never let a worker exception reach the UI thread
      out.ok = false;
      out.message = std::string("exception while decoding: ") + e.what();
    } catch (...) {
      out.ok = false;
      out.message = "unknown exception while decoding";
    }
    out.elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return out;
  });
}

void FramePreview::HandleResult(Output& out, ID3D11Device* device, ID3D11DeviceContext* context) {
  if (!out.ok) {
    status_kind_ = StatusKind::Error;
    status_ = out.message.empty() ? "decode failed" : out.message;
    return;
  }
  const auto& img = out.image;
  std::string err;
  bool shown = false;
  if (img.hardware) {
    shown = converter_.Convert(device, context, img.gpu, err);
    if (shown) {
      showing_gpu_ = true;
      texture_.Release();
    }
  } else {
    shown = texture_.Upload(device, img.bgra.data(), img.width, img.height);
    if (shown) {
      showing_gpu_ = false;
      converter_.Release();
    } else {
      err = "texture upload failed";
    }
  }
  if (!shown) {
    status_kind_ = StatusKind::Error;
    status_ = err;
    return;
  }

  pipeline_ = img.hardware ? kHwPipeline : kSwPipeline;
  if (!img.fallback_reason.empty()) {
    status_kind_ = StatusKind::Warn;
    status_ = "HW not available, shown with SW: " + img.fallback_reason;
  } else if (!out.message.empty()) {
    status_kind_ = StatusKind::Warn;
    status_ = out.message;
  } else {
    status_kind_ = StatusKind::Ok;
    status_ = img.hardware ? "decoded on GPU" : "decoded on CPU";
  }
  char info[256];
  snprintf(info, sizeof(info), "record #%zu | %dx%d | %s | %s %s | chain %zu | decode %.1f ms", out.record, img.width, img.height,
           img.pixel_format.c_str(), img.bt709 ? "BT.709" : "BT.601", img.full_range ? "full" : "limited", out.chain_length, out.elapsed_ms);
  image_info_ = info;
}

void FramePreview::DrawWindow(ID3D11Device* device, ID3D11DeviceContext* context, bool& hw_mode, bool* open) {
  device_ = device;
  if (playback_)
    playback_->Update(device, context);
  hw_mode_ = hw_mode;
  if (playback_) {
    const bool playing = playback_->Active();
    if (playing && !playback_was_active_)
      StopLive();  // the timeline was used: its picture replaces the live one
    playback_was_active_ = playing;
  }
  if (live_)
    live_->Update(device, context, hw_mode_);  // every UI frame: pictures are shown when due

  if (auto out = task_.TakeIfReady()) {
    if (discard_running_)
      discard_running_ = false;  // decoded for a record that Reset() dropped
    else
      HandleResult(*out, device, context);
    // `out` (and its GPU surface reference) is released here, after the GPU copy.
    if (pending_) {
      Job next = std::move(*pending_);
      pending_.reset();
      Launch(std::move(next));
    }
  }

  if (!ImGui::Begin("Frame Preview", open)) {
    ImGui::End();
    return;
  }

  // ---- HW / SW selector ----
  ImGui::TextUnformatted("Decode:");
  ImGui::SameLine();
  int mode = hw_mode ? 0 : 1;
  bool changed = ImGui::RadioButton("HW (GPU only)", &mode, 0);
  ImGui::SameLine();
  changed |= ImGui::RadioButton("SW (CPU)", &mode, 1);
  ui::HelpMarker("HW: D3D11VA decoding on the GPU, then the picture is copied and color-converted on the GPU by a "
                 "pixel shader - no CPU copy.\nIf the codec/GPU has no D3D11VA support, the frame is decoded with SW "
                 "and a warning is shown.\n\nSW: FFmpeg software decoding and CPU color conversion.");
  ImGui::SameLine();
  ImGui::Checkbox("Fit", &fit_);
  if (changed) {
    hw_mode = (mode == 0);
    hw_mode_ = hw_mode;
    if (last_job_)
      Request(*last_job_);  // re-decode the current frame in the new mode
  }

  if (!record_) {
    // No record peeked yet: the timeline below can still be used to pick a position.
    if (ImGui::BeginTabBar("preview_tabs")) {
      if (ImGui::BeginTabItem("Picture")) {
        DrawPictureTab();
        ImGui::EndTabItem();
      }
      ImGui::EndTabBar();
    }
    ImGui::End();
    return;
  }

  const FrameRecord& r = *record_;
  if (live_ && live_->Active())
    ImGui::Text("[RTSP live] %s", live_->Label().c_str());
  else if (playback_ && playback_->Active())
    ImGui::Text("[Timeline playback]");
  else
    ImGui::Text("[%s] #%zu  %s", source_.c_str(), r.index, tester::KindName(r.kind));
  if (task_.Busy()) {
    ImGui::SameLine();
    ImGui::TextColored(ui::ColorWarn(), "decoding...");
  }

  if (ImGui::BeginTabBar("preview_tabs")) {
    if (ImGui::BeginTabItem("Picture")) {
      DrawPictureTab();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Details")) {
      if (ImGui::BeginTable("details", 2, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg)) {
        auto row = [](const char* k, const std::string& v) {
          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(0);
          ImGui::TextUnformatted(k);
          ImGui::TableSetColumnIndex(1);
          ImGui::TextUnformatted(v.c_str());
        };
        row("Index", std::to_string(r.index));
        row("Group", std::to_string(r.group_index));
        row("Kind", tester::KindName(r.kind));
        row("ArchiveType", std::to_string(r.archive_type));
        if (r.IsVideo()) {
          row("Codec", tester::CodecName(r.codec));
          row("Frame type", tester::FrameTypeName(r.frame_type));
          row("Resolution", std::to_string(r.width) + "x" + std::to_string(r.height));
          row("D3D11VA decoder", tester::FrameDecoder::HasD3D11VA(r.codec) ? "available" : "not available");
        }
        row("Packet size", std::to_string(r.packet_size));
        row("Payload size", std::to_string(tester::PayloadSize(r)));
        row("Epoch ms", std::to_string(r.timestamp_ms));
        row("UTC", tester::FormatUtc(r.timestamp_ms));
        row("Local", tester::FormatLocal(r.timestamp_ms));
        ImGui::EndTable();
      }
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Payload text")) {
      const bool can_format = payload_kind_ != tester::TextKind::Plain;
      {
        ui::DisabledScope d(!can_format);
        // Toggle: 정렬 = tab-indented, one element per line / 원본 = raw payload
        if (ImGui::Button(payload_formatted_ ? "원본###fmt" : "정렬###fmt"))
          payload_formatted_ = !payload_formatted_;
      }
      ImGui::SetItemTooltip(can_format ? "XML/JSON 줄바꿈 + 탭 들여쓰기 / 원본 보기 전환" : "XML/JSON이 아닌 텍스트는 정렬하지 않습니다");
      const bool show_pretty = payload_formatted_ && can_format;
      std::string& shown = show_pretty ? payload_pretty_ : payload_text_;
      ImGui::SameLine();
      if (ImGui::Button("Copy"))
        ImGui::SetClipboardText(shown.c_str());
      ImGui::SameLine();
      ImGui::TextDisabled("%s | %zu bytes%s", tester::TextKindName(payload_kind_), payload_text_.size(), show_pretty ? " | 정렬됨" : "");
      ImGui::InputTextMultiline("##payload", shown.data(), shown.size() + 1, ImVec2(-1, -1), ImGuiInputTextFlags_ReadOnly);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Hex")) {
      if (hex_window_) {
        ImGui::TextDisabled("Shown in the 'Hex Viewer' window.");
        if (ImGui::Button("탭으로 되돌리기"))
          hex_window_ = false;
      } else {
        if (ImGui::SmallButton("별도 창으로"))
          hex_window_ = true;
        ImGui::SetItemTooltip("Open the hex viewer in its own dockable window");
        hex_view_.Draw("hex_tab");
      }
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  ImGui::End();

  if (hex_window_) {
    if (ImGui::Begin("Hex Viewer", &hex_window_)) {
      if (record_)
        ImGui::TextDisabled("[%s] #%zu %s | %zu bytes", source_.c_str(), record_->index, tester::KindName(record_->kind),
                            tester::PayloadSize(*record_));
      hex_view_.Draw("hex_window");
    }
    ImGui::End();
  }
}

void FramePreview::DrawPictureTab() {
  const bool live_picture = live_ && live_->Active();
  const bool player_picture = !live_picture && playback_ && playback_->Active();
  if (live_picture) {
    live_->DrawInfo();  // fixed two lines: the picture below must not move as the numbers change
  } else if (live_ && live_->Running()) {
    ImGui::TextDisabled("live %s: waiting for the first key frame...", live_->Label().c_str());
  } else if (player_picture) {
    ImGui::TextDisabled("%s", playback_->PictureInfo().c_str());
  } else if (record_) {
    ImVec4 c = status_kind_ == StatusKind::Error ? ui::ColorError()
               : status_kind_ == StatusKind::Warn ? ui::ColorWarn()
               : status_kind_ == StatusKind::Ok   ? ui::ColorOk()
                                                  : ui::ColorDim();
    ImGui::TextColored(c, "%s", status_.c_str());
    if (!pipeline_.empty())
      ImGui::TextDisabled("%s", pipeline_.c_str());
    if (!image_info_.empty())
      ImGui::TextDisabled("%s", image_info_.c_str());
  } else {
    ImGui::TextDisabled("Select a record in 'Archive File' or 'Archive Reader', or click the timeline below.");
  }

  // Picture area: everything above the playback controls.
  const float controls_h = playback_ ? playback_->ControlsHeight() : 0.0f;
  const float area_h = std::max(ImGui::GetContentRegionAvail().y - controls_h, 60.0f);
  ImGui::BeginChild("picture_area", ImVec2(0, area_h), ImGuiChildFlags_None, fit_ ? ImGuiWindowFlags_None : ImGuiWindowFlags_HorizontalScrollbar);
  if (live_picture) {
    live_->DrawPicture(ImGui::GetContentRegionAvail(), fit_);
  } else if (live_ && live_->Running()) {
    // nothing to show until the live decoder has its first picture
  } else if (player_picture) {
    playback_->DrawPicture(ImGui::GetContentRegionAvail(), fit_);
  } else {
    void* tex_id = showing_gpu_ ? static_cast<void*>(converter_.Srv()) : texture_.Id();
    const int tw = showing_gpu_ ? converter_.Width() : texture_.Width();
    const int th = showing_gpu_ ? converter_.Height() : texture_.Height();
    if (tex_id && tw > 0 && th > 0) {
      ImVec2 avail = ImGui::GetContentRegionAvail();
      ImVec2 size(static_cast<float>(tw), static_cast<float>(th));
      if (fit_ && avail.x > 0 && avail.y > 0) {
        float scale = std::min(avail.x / size.x, avail.y / size.y);
        size = ImVec2(size.x * scale, size.y * scale);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail.x - size.x) * 0.5f);
      }
      ImGui::Image(reinterpret_cast<ImTextureID>(tex_id), size);
    }
  }
  ImGui::EndChild();
  if (playback_)
    playback_->DrawControls();
}
