#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <opencv2/core/mat.hpp>

#include "core/metrics.hpp"
#include "vision/detection.hpp"
#include "vision/detector_backend.hpp"

namespace sentinel::vision {

struct InferenceRequest {
  std::string camera_id;
  std::uint64_t frame_seq = 0;
  cv::Mat frame;  // BGR analysis frame
  std::int64_t timestamp_mono_ms = 0;
};

struct InferenceResult {
  std::string camera_id;
  std::uint64_t frame_seq = 0;
  std::int64_t timestamp_mono_ms = 0;
  std::vector<Detection> detections;
  bool failed = false;
  std::string error;
};

using InferenceCallback = std::function<void(InferenceResult)>;
using DetectorBackendFactory = std::function<std::unique_ptr<IDetectorBackend>()>;

struct InferenceServiceOptions {
  int workers = 2;
  std::size_t max_queue_depth = 16;  // max distinct cameras with a pending request
  InferenceCallback on_result;       // invoked from worker threads; must be thread-safe
  core::MetricsRegistry* metrics = nullptr;
};

// Shared inference scheduler + worker pool (Section 6.4). At most one request
// is pending per camera in a fair round-robin order; a newer frame replaces the
// stale pending frame for the same camera; when the queue is full the oldest
// pending camera request is dropped. Each worker owns its own backend instance
// created by the factory. Metrics: frames_dropped{camera_id}, queue_depth,
// detect_latency_ms histogram.
class InferenceService {
 public:
  InferenceService(DetectorBackendFactory backend_factory, InferenceServiceOptions options);
  ~InferenceService();

  InferenceService(const InferenceService&) = delete;
  InferenceService& operator=(const InferenceService&) = delete;

  // Creates the worker backends and starts the worker threads. Throws
  // std::runtime_error if the backend factory returns null.
  void start();
  // Drops pending requests, stops the workers and joins them. Idempotent.
  void stop();

  // Returns false when the service is not running or the request is invalid
  // (empty camera_id or empty frame).
  bool submit(InferenceRequest request);

  [[nodiscard]] std::size_t pending_count() const;
  [[nodiscard]] std::uint64_t dropped_count() const;
  [[nodiscard]] std::uint64_t processed_count() const;
  [[nodiscard]] std::uint64_t failed_count() const;
  [[nodiscard]] bool running() const;

 private:
  void worker_loop(std::unique_ptr<IDetectorBackend> backend);
  void update_queue_gauge_locked() const;

  DetectorBackendFactory backend_factory_;
  InferenceServiceOptions options_;
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<std::string> order_;  // round-robin pending camera ids
  std::unordered_map<std::string, InferenceRequest> pending_;
  std::vector<std::thread> workers_;
  bool running_ = false;
  bool stopping_ = false;
  std::uint64_t dropped_count_ = 0;
  std::uint64_t processed_count_ = 0;
  std::uint64_t failed_count_ = 0;
};

}  // namespace sentinel::vision
