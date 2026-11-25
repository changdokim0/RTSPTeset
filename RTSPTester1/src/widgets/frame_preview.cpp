#include "widgets/frame_preview.h"

#include <chrono>
#include <memory>

#include "imgui.h"
#include "tester/archive_file.h"
#include "tester/time_util.h"
#include "widgets/ui_util.h"

using tester::FrameRecord;

FramePreview::FramePreview() : decoder_(std::make_unique<tester::FrameDecoder>()) {}
FramePreview::~FramePreview() = default;  // task_ (declared after decoder_) waits for a running job first

void FramePreview::Show(const std::string& source, const std::vector<FrameRecord>& records, size_t index, bool hw_decode) {
  if (index >= records.size())
    return;
  source_ = source;
  record_ = records[index];
  payload_text_ = record_->kind == tester::RecordKind::Meta ? tester::PayloadText(*record_) : std::string();
  hex_ = tester::HexDump(tester::PayloadData(*record_), tester::PayloadSize(*record_));

  if (!record_->IsVideo())
    return;  // keep the last picture; details show the selected record

  Job job;
  job.record = index;
  job.codec = record_->codec;
  job.hw = hw_decode;
  for (size_t i : tester::DecodeChain(records, index))
    job.chain.push_back(records[i]);
  if (job.chain.empty()) {
    decode_ok_ = false;
    decode_status_ = "no I-frame before this frame in the current list - cannot decode";
    return;
  }
  if (!tester::FrameDecoder::IsSupported(job.codec)) {
    decode_ok_ = false;
    decode_status_ = std::string("codec not supported by this FFmpeg build: ") + tester::CodecName(job.codec);
    return;
  }
  if (task_.Busy())
    pending_ = std::move(job);
  else
    Launch(std::move(job));
}

void FramePreview::Launch(Job job) {
  decode_status_ = "decoding " + std::to_string(job.chain.size()) + " packet(s)...";
  decode_ok_ = true;
  tester::FrameDecoder* decoder = decoder_.get();
  task_.Start([decoder, job = std::move(job)]() {
    Output out;
    out.record = job.record;
    out.chain_length = job.chain.size();
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<tester::PacketView> packets;
    packets.reserve(job.chain.size());
    for (const auto& r : job.chain)
      packets.push_back({tester::PayloadData(r), tester::PayloadSize(r)});
    decoder->SetHardwareEnabled(job.hw);
    out.ok = decoder->DecodeChain(job.codec, packets, out.image, out.message);
    out.elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return out;
  });
}

void FramePreview::DrawWindow(ID3D11Device* device, bool* open) {
  if (auto out = task_.TakeIfReady()) {
    if (out->ok && texture_.Upload(device, out->image.bgra.data(), out->image.width, out->image.height)) {
      decode_ok_ = out->message.empty();
      decode_status_ = out->message.empty() ? "decoded" : out->message;
      char info[256];
      snprintf(info, sizeof(info), "record #%zu | %dx%d %s | %s | chain %zu | %.1f ms", out->record, out->image.width, out->image.height,
               out->image.pixel_format.c_str(), out->image.hardware ? "HW (D3D11VA)" : "SW", out->chain_length, out->elapsed_ms);
      image_info_ = info;
    } else {
      decode_ok_ = false;
      decode_status_ = out->message.empty() ? "decode failed" : out->message;
    }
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

  if (!record_) {
    ImGui::TextDisabled("Select a record in 'Archive File' or 'Archive Reader'.");
    ImGui::End();
    return;
  }

  const FrameRecord& r = *record_;
  ImGui::Text("[%s] #%zu  %s", source_.c_str(), r.index, tester::KindName(r.kind));
  ImGui::SameLine();
  ImGui::Checkbox("Fit", &fit_);
  if (task_.Busy()) {
    ImGui::SameLine();
    ImGui::TextColored(ui::ColorWarn(), "decoding...");
  }

  if (ImGui::BeginTabBar("preview_tabs")) {
    if (ImGui::BeginTabItem("Picture")) {
      ImGui::TextColored(decode_ok_ ? ui::ColorDim() : ui::ColorError(), "%s", decode_status_.c_str());
      if (!image_info_.empty())
        ImGui::TextDisabled("%s", image_info_.c_str());
      if (texture_.Valid()) {
        ImVec2 avail = ImGui::GetContentRegionAvail();
        ImVec2 size(static_cast<float>(texture_.Width()), static_cast<float>(texture_.Height()));
        if (fit_ && size.x > 0 && size.y > 0 && avail.x > 0 && avail.y > 0) {
          float scale = std::min(avail.x / size.x, avail.y / size.y);
          size = ImVec2(size.x * scale, size.y * scale);
          ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail.x - size.x) * 0.5f);
          ImGui::Image(reinterpret_cast<ImTextureID>(texture_.Id()), size);
        } else {
          ImGui::BeginChild("img_scroll", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
          ImGui::Image(reinterpret_cast<ImTextureID>(texture_.Id()), size);
          ImGui::EndChild();
        }
      }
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
      if (ImGui::Button("Copy"))
        ImGui::SetClipboardText(payload_text_.c_str());
      ImGui::InputTextMultiline("##payload", payload_text_.data(), payload_text_.size() + 1, ImVec2(-1, -1), ImGuiInputTextFlags_ReadOnly);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Hex")) {
      if (ImGui::Button("Copy"))
        ImGui::SetClipboardText(hex_.c_str());
      ImGui::BeginChild("hex", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
      ImGui::TextUnformatted(hex_.c_str());
      ImGui::EndChild();
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  ImGui::End();
}
