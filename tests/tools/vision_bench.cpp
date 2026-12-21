// sentinel-vision-bench: Phase 2 reference benchmark harness (manual, not CI).
//
// Runs synthetic camera workloads through the real vision stack
// (OnnxRuntimeBackend via DetectorModel + InferenceService worker pool) and
// reports p50/p95/p99 detect latency, processed/dropped counts, process CPU %
// and RSS per scenario. Each output line is one JSON object.
//
// Scenarios (analysis_fps paced per camera):
//   idle  - heartbeat cadence (0.2 FPS per camera, 5 s heartbeat)
//   busy  - continuous analysis cadence (3 FPS per camera)
//   burst - 3 FPS per camera plus a 3-frame burst per camera every second
//
// Default model: models/dfine_nano.onnx when present (D-FINE Nano, 640x640),
// otherwise tests/fixtures/models/tiny_dfine_contract.onnx (tiny contract).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <ctime>
#include <unistd.h>
#endif

#include "core/metrics.hpp"
#include "vision/detector_model.hpp"
#include "vision/inference.hpp"
#include "vision/onnx_runtime_backend.hpp"

namespace {

using nlohmann::ordered_json;

struct BenchArgs {
  double seconds = 3.0;
  std::vector<int> cameras{1, 4, 8};
  int workers = 2;
  std::string model;
  std::string out_path;
};

std::string source_root() { return SENTINEL_SOURCE_DIR; }

double cpu_seconds() {
#ifdef _WIN32
  FILETIME creation{};
  FILETIME exit_time{};
  FILETIME kernel{};
  FILETIME user{};
  if (GetProcessTimes(GetCurrentProcess(), &creation, &exit_time, &kernel, &user) == 0) {
    return 0.0;
  }
  const auto to_seconds = [](const FILETIME& time) {
    ULARGE_INTEGER value{};
    value.LowPart = time.dwLowDateTime;
    value.HighPart = time.dwHighDateTime;
    return static_cast<double>(value.QuadPart) / 1.0e7;
  };
  return to_seconds(kernel) + to_seconds(user);
#else
  timespec now{};
  if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &now) != 0) {
    return 0.0;
  }
  return static_cast<double>(now.tv_sec) + static_cast<double>(now.tv_nsec) / 1.0e9;
#endif
}

double rss_megabytes() {
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS counters{};
  if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)) == 0) {
    return 0.0;
  }
  return static_cast<double>(counters.WorkingSetSize) / (1024.0 * 1024.0);
#else
  std::ifstream statm("/proc/self/statm");
  long long total_pages = 0;
  long long resident_pages = 0;
  statm >> total_pages >> resident_pages;
  const long page_size = ::sysconf(_SC_PAGESIZE);
  return static_cast<double>(resident_pages) * static_cast<double>(page_size) /
         (1024.0 * 1024.0);
#endif
}

std::vector<int> parse_cameras(const std::string& text) {
  std::vector<int> values;
  std::stringstream stream(text);
  std::string token;
  while (std::getline(stream, token, ',')) {
    if (!token.empty()) {
      const int value = std::atoi(token.c_str());
      if (value > 0) {
        values.push_back(value);
      }
    }
  }
  return values;
}

bool parse_args(int argc, char** argv, BenchArgs& args, std::string& error) {
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    const auto next_value = [&](std::string& out) -> bool {
      if (i + 1 >= argc) {
        error = "missing value for " + std::string(arg);
        return false;
      }
      out = argv[++i];
      return true;
    };
    if (arg == "--seconds") {
      std::string value;
      if (!next_value(value)) {
        return false;
      }
      args.seconds = std::atof(value.c_str());
      if (!(args.seconds > 0.0)) {
        error = "--seconds must be positive";
        return false;
      }
    } else if (arg == "--workers") {
      std::string value;
      if (!next_value(value)) {
        return false;
      }
      args.workers = std::atoi(value.c_str());
      if (args.workers < 1) {
        error = "--workers must be >= 1";
        return false;
      }
    } else if (arg == "--cameras") {
      std::string value;
      if (!next_value(value)) {
        return false;
      }
      args.cameras = parse_cameras(value);
      if (args.cameras.empty()) {
        error = "--cameras must be a comma separated list of positive integers";
        return false;
      }
    } else if (arg == "--model") {
      if (!next_value(args.model)) {
        return false;
      }
    } else if (arg == "--out") {
      if (!next_value(args.out_path)) {
        return false;
      }
    } else if (arg == "--help" || arg == "-h") {
      std::cout << "usage: sentinel-vision-bench [--seconds N] [--cameras 1,4,8] "
                   "[--workers N] [--model PATH] [--out FILE]\n";
      std::exit(0);
    } else {
      error = "unknown argument '" + std::string(arg) + "'";
      return false;
    }
  }
  return true;
}

sentinel::vision::ModelSpec build_model_spec(const std::string& requested, std::string& note) {
  std::filesystem::path path = requested;
  const std::filesystem::path dfine_path =
      std::filesystem::path(source_root()) / "models" / "dfine_nano.onnx";
  const std::filesystem::path tiny_path = std::filesystem::path(source_root()) / "tests" /
                                          "fixtures" / "models" /
                                          "tiny_dfine_contract.onnx";
  if (path.empty()) {
    std::error_code ec;
    path = std::filesystem::exists(dfine_path, ec) ? dfine_path : tiny_path;
  }
  sentinel::vision::ModelSpec spec;
  spec.model_path = path;
  std::string hash_error;
  spec.expected_sha256 = sentinel::vision::DetectorModel::sha256_file_hex(path, hash_error);
  if (path.filename().string().find("tiny") != std::string::npos) {
    note = "tiny_dfine_contract";
    spec.model_id = "tiny_dfine_contract";
    spec.family = sentinel::vision::ModelFamily::dfine;
    spec.input_size = {64, 64};
    spec.adapter_settings.class_map = {{0, "person"}, {2, "car"}};
  } else {
    note = "dfine_nano_coco_v1";
    spec.model_id = "dfine_nano_coco_v1";
    spec.family = sentinel::vision::ModelFamily::dfine;
    spec.input_size = {640, 640};
    spec.adapter_settings.class_map = {{0, "person"},   {1, "bicycle"}, {2, "car"},
                                       {3, "motorcycle"}, {5, "bus"},     {7, "truck"}};
    spec.adapter_settings.confidence_default = 0.35F;
    spec.adapter_settings.confidence_by_class = {
        {"person", 0.35F}, {"truck", 0.40F}, {"car", 0.40F}};
    spec.adapter_settings.min_box_width_by_class = {{"person", 0.012F}};
  }
  return spec;
}

cv::Mat synthetic_frame(int width, int height, int variant) {
  cv::Mat frame(height, width, CV_8UC3);
  for (int y = 0; y < height; ++y) {
    auto* row = frame.ptr<std::uint8_t>(y);
    for (int x = 0; x < width; ++x) {
      row[x * 3 + 0] = static_cast<std::uint8_t>((x * 3 + variant * 37) % 256);
      row[x * 3 + 1] = static_cast<std::uint8_t>((y * 2 + variant * 53) % 256);
      row[x * 3 + 2] = static_cast<std::uint8_t>(((x + y) + variant * 29) % 256);
    }
  }
  const int box_w = std::max(8, width / 8);
  const int box_h = std::max(8, height / 5);
  const int box_x = (variant * (width - box_w)) / 4;
  const int box_y = (height - box_h) / 2;
  cv::rectangle(frame, cv::Rect(box_x, box_y, box_w, box_h), cv::Scalar(30, 200, 240),
                cv::FILLED);
  return frame;
}

struct ScenarioRun {
  std::string scenario;
  int cameras = 0;
  std::int64_t submitted = 0;
  std::int64_t processed = 0;
  std::int64_t failed = 0;
  std::int64_t dropped = 0;
  double wall_seconds = 0.0;
  double cpu_percent = 0.0;
  double rss_mb = 0.0;
  std::optional<sentinel::core::MetricsRegistry::HistogramSummary> latency;
};

}  // namespace

int main(int argc, char** argv) {
  BenchArgs args;
  std::string error;
  if (!parse_args(argc, argv, args, error)) {
    std::cerr << "sentinel-vision-bench: " << error << "\n";
    return 2;
  }
  std::string model_note;
  const sentinel::vision::ModelSpec spec = build_model_spec(args.model, model_note);
  std::string hash_error;
  if (spec.expected_sha256.empty()) {
    std::cerr << "sentinel-vision-bench: " << hash_error << "\n";
    return 1;
  }

  auto loaded = sentinel::vision::DetectorModel::load(spec);
  if (!loaded) {
    std::cerr << "sentinel-vision-bench: model load failed: " << loaded.error().describe()
              << "\n";
    return 1;
  }
  const std::shared_ptr<sentinel::vision::DetectorModel> model = loaded.value();
  const int frame_width = 640;
  const int frame_height = 360;
  std::vector<cv::Mat> frames;
  for (int i = 0; i < 4; ++i) {
    frames.push_back(synthetic_frame(frame_width, frame_height, i));
  }

  std::ofstream file_out;
  if (!args.out_path.empty()) {
    file_out.open(args.out_path, std::ios::binary | std::ios::trunc);
    if (!file_out) {
      std::cerr << "sentinel-vision-bench: cannot open output file " << args.out_path << "\n";
      return 1;
    }
  }
  const auto emit = [&](const ordered_json& line) {
    const std::string text = line.dump();
    std::cout << text << "\n";
    if (file_out.is_open()) {
      file_out << text << "\n";
      file_out.flush();
    }
  };

  const std::vector<std::pair<std::string, double>> scenarios{
      {"idle", 0.2}, {"busy", 3.0}, {"burst", 3.0}};
  for (const auto& [scenario, rate_hz] : scenarios) {
    for (const int camera_count : args.cameras) {
      sentinel::core::MetricsRegistry metrics;
      sentinel::vision::InferenceServiceOptions options;
      options.workers = args.workers;
      options.max_queue_depth = 16;
      options.metrics = &metrics;
      sentinel::vision::InferenceService service(
          [model]() { return std::make_unique<sentinel::vision::OnnxRuntimeBackend>(model); },
          options);
      service.start();

      std::vector<std::string> camera_ids;
      camera_ids.reserve(static_cast<std::size_t>(camera_count));
      for (int c = 0; c < camera_count; ++c) {
        camera_ids.push_back("cam_" + std::to_string(c + 1));
      }
      std::vector<double> next_due(camera_ids.size(), 0.0);
      const auto wall_start = std::chrono::steady_clock::now();
      const double cpu_start = cpu_seconds();
      std::int64_t submitted = 0;
      std::uint64_t seq = 0;
      int last_burst_slot = -1;
      const auto due_s = [&wall_start]() {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - wall_start)
            .count();
      };
      while (due_s() < args.seconds) {
        const double now = due_s();
        for (std::size_t c = 0; c < camera_ids.size(); ++c) {
          if (now >= next_due[c]) {
            sentinel::vision::InferenceRequest request;
            request.camera_id = camera_ids[c];
            request.frame_seq = ++seq;
            request.frame = frames[(seq + c) % frames.size()];
            request.timestamp_mono_ms = static_cast<std::int64_t>(now * 1000.0);
            if (service.submit(std::move(request))) {
              ++submitted;
            }
            next_due[c] += 1.0 / rate_hz;
            if (next_due[c] < now - 1.0) {
              next_due[c] = now + 1.0 / rate_hz;
            }
          }
        }
        if (scenario == "burst") {
          const int slot = static_cast<int>(now);
          if (slot != last_burst_slot) {
            last_burst_slot = slot;
            for (const std::string& camera_id : camera_ids) {
              for (int extra = 0; extra < 3; ++extra) {
                sentinel::vision::InferenceRequest request;
                request.camera_id = camera_id;
                request.frame_seq = ++seq;
                request.frame = frames[(seq + camera_id.size()) % frames.size()];
                request.timestamp_mono_ms = static_cast<std::int64_t>(now * 1000.0);
                if (service.submit(std::move(request))) {
                  ++submitted;
                }
              }
            }
          }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }

      // Drain in-flight work before collecting the numbers.
      const auto drain_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
      while (std::chrono::steady_clock::now() < drain_deadline) {
        const std::int64_t finished = static_cast<std::int64_t>(service.processed_count()) +
                                      static_cast<std::int64_t>(service.failed_count());
        const std::int64_t effective =
            submitted - static_cast<std::int64_t>(service.dropped_count());
        if (service.pending_count() == 0 && finished >= effective) {
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      const auto wall_end = std::chrono::steady_clock::now();
      const double cpu_end = cpu_seconds();
      ScenarioRun run;
      run.scenario = scenario;
      run.cameras = camera_count;
      run.submitted = submitted;
      run.processed = static_cast<std::int64_t>(service.processed_count());
      run.failed = static_cast<std::int64_t>(service.failed_count());
      run.dropped = static_cast<std::int64_t>(service.dropped_count());
      run.wall_seconds =
          std::chrono::duration<double>(wall_end - wall_start).count();
      run.cpu_percent = run.wall_seconds > 0.0
                            ? ((cpu_end - cpu_start) / run.wall_seconds) * 100.0
                            : 0.0;
      run.rss_mb = rss_megabytes();
      run.latency = metrics.histogram("detect_latency_ms");
      service.stop();

      ordered_json line = ordered_json::object();
      line["scenario"] = run.scenario;
      line["cameras"] = run.cameras;
      line["workers"] = args.workers;
      line["model"] = model_note;
      line["model_load_ms"] = model->load_ms();
      line["frame"] = std::to_string(frame_width) + "x" + std::to_string(frame_height);
      line["seconds"] = args.seconds;
      line["submitted"] = run.submitted;
      line["processed"] = run.processed;
      line["failed"] = run.failed;
      line["dropped"] = run.dropped;
      line["wall_seconds"] = run.wall_seconds;
      line["cpu_percent"] = run.cpu_percent;
      line["rss_mb"] = run.rss_mb;
      if (run.latency.has_value() && run.latency->count > 0) {
        line["latency_ms"] = ordered_json{{"count", run.latency->count},
                                          {"p50", run.latency->p50},
                                          {"p95", run.latency->p95},
                                          {"p99", run.latency->p99},
                                          {"mean", run.latency->sum /
                                                       static_cast<double>(run.latency->count)}};
      } else {
        line["latency_ms"] = nullptr;
      }
      emit(line);
    }
  }
  return 0;
}
