#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "async_task.h"
#include "tester/blaze_api.h"
#include "tester/settings.h"
#include "widgets/timeline_bar.h"

class BlazeTestView {
 public:
  void DrawServer(tester::RtspSettings& s);
  bool DrawLogin();
  void Login(const tester::RtspSettings& s);
  void DrawChannels(tester::RtspSettings& s);
  std::optional<uint64_t> DrawTimeline(const tester::RtspSettings& s);

 private:
  struct ConnectResult {
    std::shared_ptr<tester::BlazeClient> client;
    std::vector<tester::BlazeChannel> channels;
    std::string error;
  };

  void Poll();
  void LoadTimeline(const tester::RtspSettings& s, std::vector<std::string> ids, uint64_t from_ms, uint64_t to_ms);
  std::string ChannelLabel(const std::string& id) const;

  AsyncTask<ConnectResult> connect_task_;
  AsyncTask<std::vector<tester::ChannelTimeline>> timeline_task_;
  std::shared_ptr<tester::BlazeClient> client_;
  std::vector<tester::BlazeChannel> channels_;
  bool select_from_server_ = false;
  std::string status_;
  bool status_ok_ = true;
  std::string filter_;
  std::vector<tester::ChannelTimeline> timelines_;
  std::vector<tester::RecordedRange> common_;
  ui::TimelineWindow window_;
  uint64_t recorded_from_ms_ = 0;
  uint64_t recorded_to_ms_ = 0;
  int range_index_ = 2;
  std::string timeline_status_;
  bool timeline_ok_ = true;
};
