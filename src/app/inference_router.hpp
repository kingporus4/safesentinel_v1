#pragma once

#include <deque>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "vision/inference.hpp"

namespace sentinel::app {

// Thread-safe per-camera routing of inference results from InferenceService
// worker threads to the owning camera pipeline thread. Camera pipelines keep
// at most one request in flight per camera, so results arrive in order.
class InferenceResultRouter {
 public:
  void push(vision::InferenceResult result) {
    std::lock_guard<std::mutex> lock(mutex_);
    queues_[result.camera_id].push_back(std::move(result));
  }

  std::vector<vision::InferenceResult> drain(const std::string& camera_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = queues_.find(camera_id);
    if (it == queues_.end() || it->second.empty()) {
      return {};
    }
    std::vector<vision::InferenceResult> results(
        std::make_move_iterator(it->second.begin()),
        std::make_move_iterator(it->second.end()));
    it->second.clear();
    return results;
  }

 private:
  mutable std::mutex mutex_;
  std::map<std::string, std::deque<vision::InferenceResult>> queues_;
};

}  // namespace sentinel::app
