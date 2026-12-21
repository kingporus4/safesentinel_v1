#include "vision/inference.hpp"

#include <chrono>
#include <exception>
#include <stdexcept>
#include <string>
#include <utility>

namespace sentinel::vision {
namespace {

core::MetricLabels camera_labels(const std::string& camera_id) {
  return core::MetricLabels{{"camera_id", camera_id}};
}

}  // namespace

InferenceService::InferenceService(DetectorBackendFactory backend_factory,
                                   InferenceServiceOptions options)
    : backend_factory_(std::move(backend_factory)), options_(std::move(options)) {
  if (!backend_factory_) {
    throw std::invalid_argument("InferenceService requires a backend factory");
  }
  if (options_.workers < 1) {
    throw std::invalid_argument("InferenceService workers must be at least 1");
  }
  if (options_.max_queue_depth < 1) {
    throw std::invalid_argument("InferenceService max_queue_depth must be at least 1");
  }
}

InferenceService::~InferenceService() { stop(); }

void InferenceService::start() {
  std::vector<std::unique_ptr<IDetectorBackend>> backends;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_) {
      return;
    }
    stopping_ = false;
    running_ = true;
    order_.clear();
    pending_.clear();
  }
  try {
    backends.reserve(static_cast<std::size_t>(options_.workers));
    for (int i = 0; i < options_.workers; ++i) {
      std::unique_ptr<IDetectorBackend> backend = backend_factory_();
      if (!backend) {
        throw std::runtime_error("InferenceService backend factory returned null");
      }
      backends.push_back(std::move(backend));
    }
  } catch (...) {
    std::lock_guard<std::mutex> lock(mutex_);
    running_ = false;
    throw;
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    workers_.reserve(static_cast<std::size_t>(options_.workers));
    for (auto& backend : backends) {
      workers_.emplace_back([this, instance = std::move(backend)]() mutable {
        worker_loop(std::move(instance));
      });
    }
  }
}

void InferenceService::stop() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_ && workers_.empty()) {
      return;
    }
    stopping_ = true;
    running_ = false;
    order_.clear();
    pending_.clear();
    update_queue_gauge_locked();
  }
  cv_.notify_all();
  for (std::thread& worker : workers_) {
    if (worker.joinable()) {
      worker.join();
    }
  }
  workers_.clear();
}

bool InferenceService::submit(InferenceRequest request) {
  if (request.camera_id.empty() || request.frame.empty()) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!running_ || stopping_) {
    return false;
  }
  const auto existing = pending_.find(request.camera_id);
  if (existing != pending_.end()) {
    // Newest frame replaces the stale pending frame for this camera.
    existing->second = std::move(request);
    ++dropped_count_;
    if (options_.metrics != nullptr) {
      options_.metrics->increment("frames_dropped", camera_labels(existing->first), 1);
    }
    return true;
  }
  if (pending_.size() >= options_.max_queue_depth) {
    // Drop-oldest on overflow: evict the camera at the head of the queue.
    const std::string evicted = order_.front();
    order_.pop_front();
    pending_.erase(evicted);
    ++dropped_count_;
    if (options_.metrics != nullptr) {
      options_.metrics->increment("frames_dropped", camera_labels(evicted), 1);
    }
  }
  order_.push_back(request.camera_id);
  pending_.emplace(request.camera_id, std::move(request));
  update_queue_gauge_locked();
  cv_.notify_one();
  return true;
}

void InferenceService::update_queue_gauge_locked() const {
  if (options_.metrics != nullptr) {
    options_.metrics->set_gauge("queue_depth", static_cast<double>(pending_.size()));
  }
}

void InferenceService::worker_loop(std::unique_ptr<IDetectorBackend> backend) {
  for (;;) {
    InferenceRequest request;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      cv_.wait(lock, [this] { return stopping_ || !order_.empty(); });
      if (stopping_) {
        return;
      }
      const std::string camera_id = order_.front();
      order_.pop_front();
      const auto it = pending_.find(camera_id);
      if (it == pending_.end()) {
        continue;
      }
      request = std::move(it->second);
      pending_.erase(it);
      update_queue_gauge_locked();
    }

    InferenceResult result;
    result.camera_id = request.camera_id;
    result.frame_seq = request.frame_seq;
    result.timestamp_mono_ms = request.timestamp_mono_ms;
    const auto started = std::chrono::steady_clock::now();
    try {
      result.detections = backend->detect(request.frame);
    } catch (const std::exception& error) {
      result.failed = true;
      result.error = error.what();
    } catch (...) {
      result.failed = true;
      result.error = "unknown inference error";
    }
    const double elapsed_ms =
        static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - started)
                                .count()) /
        1000.0;

    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (result.failed) {
        ++failed_count_;
      } else {
        ++processed_count_;
      }
    }
    if (options_.metrics != nullptr) {
      options_.metrics->observe("detect_latency_ms", elapsed_ms);
    }
    if (options_.on_result) {
      try {
        options_.on_result(result);
      } catch (...) {
        // A failing result consumer must never terminate an inference worker.
      }
    }
  }
}

std::size_t InferenceService::pending_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return pending_.size();
}

std::uint64_t InferenceService::dropped_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return dropped_count_;
}

std::uint64_t InferenceService::processed_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return processed_count_;
}

std::uint64_t InferenceService::failed_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return failed_count_;
}

bool InferenceService::running() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return running_;
}

}  // namespace sentinel::vision
