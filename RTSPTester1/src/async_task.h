#pragma once
// Runs one job on a background thread and lets the UI poll for the result each frame.

#include <chrono>
#include <future>
#include <optional>
#include <utility>

template <typename T>
class AsyncTask {
 public:
  template <typename F>
  void Start(F&& fn) {
    future_ = std::async(std::launch::async, std::forward<F>(fn));
  }
  bool Busy() const { return future_.valid() && future_.wait_for(std::chrono::seconds(0)) != std::future_status::ready; }
  // Returns the result once (and resets) when the job has finished.
  std::optional<T> TakeIfReady() {
    if (future_.valid() && future_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
      return future_.get();
    return std::nullopt;
  }

 private:
  std::future<T> future_;  // destructor waits for a running job
};
