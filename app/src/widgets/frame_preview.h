#pragma once
// Decodes the selected video frame (its GOP chain) on a worker thread and shows it,
// together with details / payload text / hex dump of the selected record.
//
//   HW mode: D3D11VA decode -> GPU slice copy -> pixel shader YUV->RGB (never touches CPU memory)
//   SW mode: CPU decode -> CPU YUV->RGB -> texture upload

#include <d3d11.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "async_task.h"
#include "gpu_texture.h"
#include "widgets/hex_view.h"
#include "tester/frame_decoder.h"
#include "tester/frame_record.h"
#include "tester/gpu_yuv_converter.h"
#include "tester/live_feed.h"
#include "tester/text_format.h"

class FramePreview {
 public:
  FramePreview();
  ~FramePreview();

  // `source` names who asked (e.g. "Archive File"). Records are copied (buffers are shared_ptr).
  void Show(const std::string& source, const std::vector<tester::FrameRecord>& records, size_t index);
  const std::string& Source() const { return source_; }
  // Draws the "Frame Preview" window. `hw_mode` is the persisted HW/SW choice.
  void DrawWindow(ID3D11Device* device, ID3D11DeviceContext* context, bool& hw_mode, bool* open);
  // Timeline / player drawn under the picture (owned by AppContext); `owner` is the panel it belongs to.
  void SetPlayback(class PlaybackView* playback, std::string owner) {
    playback_ = playback;
    playback_owner_ = std::move(owner);
  }
  // Panel the shown picture / record came from; empty when nothing is shown.
  std::string Owner() const;
  // Back to the empty state (e.g. its owner panel left the screen): stops the live picture, pauses
  // the timeline picture, drops the record, its picture and a decode that is still running.
  void Reset();
  // Live picture of an RTSP session (owned by AppContext). It is shown until another record is
  // shown, the timeline plays, or StopLive().
  void SetLive(class LiveView* live) { live_ = live; }
  void StartLive(std::shared_ptr<tester::LiveFeed> feed, const std::string& source, const std::string& label);
  void StopLive();

 private:
  struct Job {
    size_t record = 0;
    Pnx::Media::VideoCodecType codec{};
    std::vector<tester::FrameRecord> chain;
    bool hw = true;
    ID3D11Device* device = nullptr;
  };
  struct Output {
    size_t record = 0;
    bool ok = false;
    bool requested_hw = false;
    std::string message;
    tester::DecodedImage image;
    size_t chain_length = 0;
    double elapsed_ms = 0.0;
  };

  void Request(Job job);
  void Launch(Job job);
  void HandleResult(Output& out, ID3D11Device* device, ID3D11DeviceContext* context);

  std::unique_ptr<tester::FrameDecoder> decoder_;  // only touched by the worker
  AsyncTask<Output> task_;                         // declared after decoder_: destroyed (joined) first
  std::optional<Job> pending_;                     // newest request while a decode is running
  std::optional<Job> last_job_;                    // re-run when the HW/SW mode changes
  bool discard_running_ = false;                   // Reset() while decoding: drop that result

  GpuTexture texture_;                 // SW result
  tester::GpuYuvConverter converter_;  // HW result
  bool showing_gpu_ = false;

  ID3D11Device* device_ = nullptr;
  bool hw_mode_ = true;

  std::string source_;
  std::optional<tester::FrameRecord> record_;  // selected record (any kind)
  std::string payload_text_;
  std::string payload_pretty_;  // tab-indented XML/JSON
  tester::TextKind payload_kind_ = tester::TextKind::Plain;
  bool payload_formatted_ = false;  // "정렬" toggle, kept across selections
  HexView hex_view_;          // shows record_'s payload (kept alive by record_)
  bool hex_window_ = false;   // hex viewer popped out into its own dockable window
  std::string status_;
  enum class StatusKind { Info, Ok, Warn, Error } status_kind_ = StatusKind::Info;
  std::string pipeline_;
  std::string image_info_;
  bool fit_ = true;
  class PlaybackView* playback_ = nullptr;
  std::string playback_owner_;
  class LiveView* live_ = nullptr;
  bool playback_was_active_ = false;  // the timeline taking over stops the live picture
  void DrawPictureTab();
};
