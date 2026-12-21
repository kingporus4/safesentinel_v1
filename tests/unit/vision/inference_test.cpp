#include "vision/inference.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>

#include "core/metrics.hpp"
#include "vision/detection.hpp"
#include "vision/detector_backend.hpp"

using sentinel::core::MetricsRegistry;
using sentinel::vision::Detection;
using sentinel::vision::DetectorBackendFactory;
using sentinel::vision::IDetectorBackend;
using sentinel::vision::InferenceRequest;
using sentinel::vision::InferenceResult;
using sentinel::vision::InferenceService;
using sentinel::vision::InferenceServiceOptions;

namespace {

cv::Mat tag_frame(std::uint64_t tag) {
  cv::Mat frame(8, 8, CV_8UC3, cv::Scalar(0, 0, 0));
  frame.at<cv::Vec3b>(0, 0)[0] = static_cast<std::uint8_t>(tag % 251);
  return frame;
}

bool wait_until(const std::function<bool()>& predicate, int timeout_ms = 5000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return predicate();
}

struct Collector {
  std::mutex mutex;
  std::condition_variable cv;
  std::vector<InferenceResult> results;

  void add(InferenceResult result) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      results.push_back(std::move(result));
    }
    cv.notify_all();
  }
  bool wait_for(std::size_t count) {
    std::unique_lock<std::mutex> lock(mutex);
    return cv.wait_for(lock, std::chrono::seconds(10),
                       [&] { return results.size() >= count; });
  }
  std::vector<InferenceResult> snapshot() {
    std::lock_guard<std::mutex> lock(mutex);
    return results;
  }
};

struct Gate {
  std::mutex mutex;
  std::condition_variable cv;
  bool open = false;
  int entered = 0;

  void enter() {
    std::unique_lock<std::mutex> lock(mutex);
    ++entered;
    cv.notify_all();
    cv.wait(lock, [this] { return open; });
  }
  bool wait_entered(int count) {
    std::unique_lock<std::mutex> lock(mutex);
    return cv.wait_for(lock, std::chrono::seconds(10), [&] { return entered >= count; });
  }
  void release() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      open = true;
    }
    cv.notify_all();
  }
};

class MockBackend final : public IDetectorBackend {
 public:
  explicit MockBackend(std::function<std::vector<Detection>(const cv::Mat&)> handler)
      : handler_(std::move(handler)) {}

  std::vector<Detection> detect(const cv::Mat& frame) override { return handler_(frame); }

 private:
  std::function<std::vector<Detection>(const cv::Mat&)> handler_;
};

InferenceRequest make_request(std::string camera_id, std::uint64_t seq, std::uint64_t tag) {
  InferenceRequest request;
  request.camera_id = std::move(camera_id);
  request.frame_seq = seq;
  request.frame = tag_frame(tag);
  request.timestamp_mono_ms = static_cast<std::int64_t>(seq) * 100;
  return request;
}

}  // namespace

TEST(InferenceServiceTest, DeliversResultsForMultipleCameras) {
  Collector collector;
  MetricsRegistry metrics;
  std::atomic<int> created{0};
  InferenceServiceOptions options;
  options.workers = 2;
  options.max_queue_depth = 8;
  options.metrics = &metrics;
  options.on_result = [&collector](InferenceResult result) { collector.add(std::move(result)); };

  InferenceService service(
      [&created]() {
        ++created;
        return std::make_unique<MockBackend>([](const cv::Mat& frame) {
          Detection detection;
          detection.class_id = 0;
          detection.class_name = "person";
          detection.score = static_cast<float>(frame.at<cv::Vec3b>(0, 0)[0]) / 255.0F;
          detection.x1 = 0.1F;
          detection.y1 = 0.1F;
          detection.x2 = 0.3F;
          detection.y2 = 0.4F;
          detection.anchor_x = 0.2F;
          detection.anchor_y = 0.4F;
          return std::vector<Detection>{detection};
        });
      },
      options);
  service.start();
  EXPECT_TRUE(service.running());
  EXPECT_EQ(created.load(), 2);

  const std::vector<std::pair<std::string, std::uint64_t>> requests{
      {"cam_a", 1}, {"cam_a", 2}, {"cam_b", 7}, {"cam_b", 8}, {"cam_a", 3}};
  std::size_t expected = 0;
  for (const auto& [camera, seq] : requests) {
    ASSERT_TRUE(service.submit(make_request(camera, seq, seq * 10)));
    ++expected;
    ASSERT_TRUE(collector.wait_for(expected)) << camera << " " << seq;
  }
  const auto results = collector.snapshot();
  ASSERT_EQ(results.size(), requests.size());
  for (std::size_t i = 0; i < requests.size(); ++i) {
    EXPECT_EQ(results[i].camera_id, requests[i].first);
    EXPECT_EQ(results[i].frame_seq, requests[i].second);
    EXPECT_EQ(results[i].timestamp_mono_ms, static_cast<std::int64_t>(requests[i].second) * 100);
    EXPECT_FALSE(results[i].failed);
    ASSERT_EQ(results[i].detections.size(), 1U);
    EXPECT_NEAR(results[i].detections[0].score,
                static_cast<float>((requests[i].second * 10) % 251) / 255.0F, 1e-5F);
  }
  EXPECT_EQ(service.processed_count(), requests.size());
  EXPECT_EQ(service.failed_count(), 0U);
  EXPECT_EQ(service.dropped_count(), 0U);
  EXPECT_TRUE(wait_until([&] { return service.pending_count() == 0; }));
  const auto latency = metrics.histogram("detect_latency_ms");
  ASSERT_TRUE(latency.has_value());
  EXPECT_EQ(latency->count, requests.size());
  ASSERT_TRUE(metrics.gauge("queue_depth").has_value());
  EXPECT_DOUBLE_EQ(*metrics.gauge("queue_depth"), 0.0);
  service.stop();
  EXPECT_FALSE(service.running());
  EXPECT_FALSE(service.submit(make_request("cam_x", 99, 5)));
}

TEST(InferenceServiceTest, ReplacesStalePendingFrameForSameCamera) {
  Collector collector;
  Gate gate;
  MetricsRegistry metrics;
  InferenceServiceOptions options;
  options.workers = 1;
  options.max_queue_depth = 4;
  options.metrics = &metrics;
  options.on_result = [&collector](InferenceResult result) { collector.add(std::move(result)); };

  InferenceService service(
      [&gate]() {
        return std::make_unique<MockBackend>([&gate](const cv::Mat& frame) {
          gate.enter();
          Detection detection;
          detection.score = static_cast<float>(frame.at<cv::Vec3b>(0, 0)[0]);
          return std::vector<Detection>{detection};
        });
      },
      options);
  service.start();
  ASSERT_TRUE(service.submit(make_request("cam_a", 0, 1)));
  ASSERT_TRUE(gate.wait_entered(1));
  ASSERT_TRUE(service.submit(make_request("cam_a", 1, 2)));
  ASSERT_TRUE(service.submit(make_request("cam_a", 2, 3)));
  EXPECT_EQ(service.dropped_count(), 1U);
  EXPECT_EQ(metrics.counter("frames_dropped", {{"camera_id", "cam_a"}}), 1);
  EXPECT_EQ(service.pending_count(), 1U);
  gate.release();
  ASSERT_TRUE(collector.wait_for(2));
  const auto results = collector.snapshot();
  ASSERT_EQ(results.size(), 2U);
  EXPECT_EQ(results[0].frame_seq, 0U);
  EXPECT_FLOAT_EQ(results[0].detections[0].score, 1.0F);
  EXPECT_EQ(results[1].frame_seq, 2U);
  EXPECT_FLOAT_EQ(results[1].detections[0].score, 3.0F);
  EXPECT_EQ(service.processed_count(), 2U);
  EXPECT_TRUE(wait_until([&] { return service.pending_count() == 0; }));
  service.stop();
}

TEST(InferenceServiceTest, RoundRobinOrderAcrossCameras) {
  Collector collector;
  Gate gate;
  InferenceServiceOptions options;
  options.workers = 1;
  options.max_queue_depth = 8;
  options.on_result = [&collector](InferenceResult result) { collector.add(std::move(result)); };

  InferenceService service(
      [&gate]() {
        return std::make_unique<MockBackend>([&gate](const cv::Mat&) {
          gate.enter();
          return std::vector<Detection>{};
        });
      },
      options);
  service.start();
  ASSERT_TRUE(service.submit(make_request("a", 1, 1)));
  ASSERT_TRUE(gate.wait_entered(1));
  ASSERT_TRUE(service.submit(make_request("b", 1, 1)));
  ASSERT_TRUE(service.submit(make_request("c", 1, 1)));
  ASSERT_TRUE(service.submit(make_request("a", 2, 2)));
  ASSERT_TRUE(service.submit(make_request("b", 2, 2)));
  EXPECT_EQ(service.dropped_count(), 1U);
  gate.release();
  ASSERT_TRUE(collector.wait_for(4));
  const auto results = collector.snapshot();
  ASSERT_EQ(results.size(), 4U);
  EXPECT_EQ(results[0].camera_id, "a");
  EXPECT_EQ(results[0].frame_seq, 1U);
  EXPECT_EQ(results[1].camera_id, "b");
  EXPECT_EQ(results[1].frame_seq, 2U);
  EXPECT_EQ(results[2].camera_id, "c");
  EXPECT_EQ(results[2].frame_seq, 1U);
  EXPECT_EQ(results[3].camera_id, "a");
  EXPECT_EQ(results[3].frame_seq, 2U);
  service.stop();
}

TEST(InferenceServiceTest, DropsOldestPendingRequestOnOverflow) {
  Collector collector;
  Gate gate;
  MetricsRegistry metrics;
  InferenceServiceOptions options;
  options.workers = 1;
  options.max_queue_depth = 2;
  options.metrics = &metrics;
  options.on_result = [&collector](InferenceResult result) { collector.add(std::move(result)); };

  InferenceService service(
      [&gate]() {
        return std::make_unique<MockBackend>([&gate](const cv::Mat&) {
          gate.enter();
          return std::vector<Detection>{};
        });
      },
      options);
  service.start();
  ASSERT_TRUE(service.submit(make_request("a", 1, 1)));
  ASSERT_TRUE(gate.wait_entered(1));
  ASSERT_TRUE(service.submit(make_request("b", 1, 1)));
  ASSERT_TRUE(service.submit(make_request("c", 1, 1)));
  ASSERT_TRUE(service.submit(make_request("d", 1, 1)));
  EXPECT_EQ(service.dropped_count(), 1U);
  EXPECT_EQ(metrics.counter("frames_dropped", {{"camera_id", "b"}}), 1);
  EXPECT_EQ(service.pending_count(), 2U);
  gate.release();
  ASSERT_TRUE(collector.wait_for(3));
  const auto results = collector.snapshot();
  ASSERT_EQ(results.size(), 3U);
  EXPECT_EQ(results[0].camera_id, "a");
  EXPECT_EQ(results[1].camera_id, "c");
  EXPECT_EQ(results[2].camera_id, "d");
  service.stop();
}

TEST(InferenceServiceTest, HandlesBackendAndCallbackFailures) {
  Collector collector;
  std::atomic<int> calls{0};
  InferenceServiceOptions options;
  options.workers = 1;
  options.max_queue_depth = 4;
  options.on_result = [&collector](InferenceResult result) {
    collector.add(result);
    if (result.camera_id == "bad_callback") {
      throw std::runtime_error("callback boom");
    }
  };

  InferenceService service(
      [&calls]() {
        return std::make_unique<MockBackend>([&calls](const cv::Mat&) {
          const int call = ++calls;
          if (call == 1) {
            throw std::runtime_error("backend boom");
          }
          return std::vector<Detection>{};
        });
      },
      options);
  service.start();
  ASSERT_TRUE(service.submit(make_request("bad_backend", 1, 1)));
  ASSERT_TRUE(collector.wait_for(1));
  {
    const auto results = collector.snapshot();
    ASSERT_EQ(results.size(), 1U);
    EXPECT_TRUE(results[0].failed);
    EXPECT_NE(results[0].error.find("backend boom"), std::string::npos);
  }
  ASSERT_TRUE(service.submit(make_request("bad_callback", 2, 2)));
  ASSERT_TRUE(collector.wait_for(2));
  ASSERT_TRUE(service.submit(make_request("ok", 3, 3)));
  ASSERT_TRUE(collector.wait_for(3));
  const auto results = collector.snapshot();
  ASSERT_EQ(results.size(), 3U);
  EXPECT_FALSE(results[2].failed);
  EXPECT_EQ(service.failed_count(), 1U);
  EXPECT_EQ(service.processed_count(), 2U);
  EXPECT_TRUE(service.running());
  EXPECT_EQ(calls.load(), 3);
  service.stop();
}

TEST(InferenceServiceTest, ValidatesOptionsAndSupportsRestart) {
  DetectorBackendFactory factory = []() {
    return std::make_unique<MockBackend>(
        [](const cv::Mat&) { return std::vector<Detection>{}; });
  };
  EXPECT_THROW(InferenceService(DetectorBackendFactory{}, InferenceServiceOptions{}),
               std::invalid_argument);
  {
    InferenceServiceOptions options;
    options.workers = 0;
    EXPECT_THROW(InferenceService(factory, options), std::invalid_argument);
  }
  {
    InferenceServiceOptions options;
    options.max_queue_depth = 0;
    EXPECT_THROW(InferenceService(factory, options), std::invalid_argument);
  }
  {
    DetectorBackendFactory null_factory = []() { return std::unique_ptr<IDetectorBackend>{}; };
    InferenceServiceOptions options;
    options.workers = 1;
    InferenceService service(null_factory, options);
    EXPECT_THROW(service.start(), std::runtime_error);
    EXPECT_FALSE(service.running());
  }

  Collector collector;
  InferenceServiceOptions options;
  options.workers = 1;
  options.on_result = [&collector](InferenceResult result) { collector.add(std::move(result)); };
  InferenceService service(factory, options);
  const InferenceRequest request = make_request("cam", 1, 1);
  EXPECT_FALSE(service.submit(request));
  InferenceRequest invalid_camera = request;
  invalid_camera.camera_id.clear();
  InferenceRequest invalid_frame = request;
  invalid_frame.frame = cv::Mat{};
  service.start();
  EXPECT_FALSE(service.submit(invalid_camera));
  EXPECT_FALSE(service.submit(invalid_frame));
  ASSERT_TRUE(service.submit(request));
  ASSERT_TRUE(collector.wait_for(1));
  service.stop();
  service.stop();
  EXPECT_FALSE(service.running());
  EXPECT_FALSE(service.submit(request));

  service.start();
  ASSERT_TRUE(service.submit(request));
  ASSERT_TRUE(collector.wait_for(2));
  service.stop();
}
