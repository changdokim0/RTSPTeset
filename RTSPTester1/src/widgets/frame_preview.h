#pragma once
// Decodes the selected video frame (its GOP chain) on a worker thread and shows it,
// together with details / payload text / hex dump of the selected record.

#include <d3d11.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "async_task.h"
#include "gpu_texture.h"
#include "tester/frame_decoder.h"
#include "tester/frame_record.h"

class FramePreview {
 public:
  FramePreview();
  ~FramePreview();

  // `source` names who asked (e.g. "Archive File"). Records are copied (buffers are shared_ptr).
  void Show(const std::string& source, const std::vector<tester::FrameRecord>& records, size_t index, bool hw_decode);
  // Draws the "Frame Preview" window.
  void DrawWindow(ID3D11Device* device, bool* open);

 private:
  struct Job {
    size_t record = 0;
    Pnx::Media::VideoCodecType codec{};
    std::vector<tester::FrameRecord> chain;
    bool hw = true;
  };
  struct Output {
    size_t record = 0;
    bool ok = false;
    std::string message;
    tester::DecodedImage image;
    size_t chain_length = 0;
    double elapsed_ms = 0.0;
  };

  void Launch(Job job);

  std::unique_ptr<tester::FrameDecoder> decoder_;  // only touched by the worker
  AsyncTask<Output> task_;
  std::optional<Job> pending_;  // newest request while a decode is running
  GpuTexture texture_;
  std::string source_;
  std::optional<tester::FrameRecord> record_;  // selected record (any kind)
  std::string payload_text_;
  std::string hex_;
  std::string decode_status_;
  bool decode_ok_ = true;
  std::string image_info_;
  bool fit_ = true;
};
