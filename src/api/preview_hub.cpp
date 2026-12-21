#include "api/preview_hub.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include <opencv2/imgproc.hpp>

#include "core/time.hpp"
#include "evidence/overlay.hpp"

namespace sentinel::api {
namespace {

constexpr std::int64_t kWantedWindowMs = 5000;

}  // namespace

PreviewHub::PreviewHub(std::function<std::int64_t()> mono_ms)
    : mono_ms_(mono_ms ? std::move(mono_ms) : [] { return core::mono_now_ms(); }) {}

void PreviewHub::publish(std::string_view camera_id, std::string jpeg,
                         std::int64_t captured_wall_ms) {
  if (camera_id.empty() || jpeg.empty()) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  Entry& entry = entries_[std::string(camera_id)];
  entry.jpeg = std::move(jpeg);
  entry.captured_wall_ms = captured_wall_ms;
}

std::optional<PreviewFrame> PreviewHub::get(std::string_view camera_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  Entry& entry = entries_[std::string(camera_id)];
  entry.last_request_mono_ms = mono_ms_();
  if (entry.jpeg.empty()) {
    return std::nullopt;
  }
  return PreviewFrame{entry.jpeg, entry.captured_wall_ms};
}

bool PreviewHub::wanted(std::string_view camera_id) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = entries_.find(std::string(camera_id));
  if (it == entries_.end()) {
    return false;
  }
  return mono_ms_() - it->second.last_request_mono_ms <= kWantedWindowMs;
}

void PreviewHub::remove_camera(std::string_view camera_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  entries_.erase(std::string(camera_id));
}

void PreviewHub::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  entries_.clear();
}

std::string render_preview_jpeg(const cv::Mat& bgr, const std::vector<track::Track>& tracks,
                                const std::vector<track::ZoneDefinition>& zones,
                                const std::string& camera_name, std::int64_t wall_ms,
                                std::string_view site_timezone, int max_width) {
  if (bgr.empty() || bgr.type() != CV_8UC3) {
    return {};
  }
  cv::Mat frame = bgr;
  if (max_width > 0 && frame.cols > max_width) {
    const double scale = static_cast<double>(max_width) / static_cast<double>(frame.cols);
    const int height =
        std::max(1, static_cast<int>(std::lround(static_cast<double>(frame.rows) * scale)));
    cv::Mat resized;
    cv::resize(frame, resized, cv::Size(max_width, height), 0.0, 0.0, cv::INTER_AREA);
    frame = resized;
  } else {
    frame = frame.clone();
  }

  static const std::array<cv::Scalar, 5> kZoneColors{
      cv::Scalar(255, 180, 60), cv::Scalar(60, 200, 255), cv::Scalar(200, 90, 220),
      cv::Scalar(90, 220, 140), cv::Scalar(120, 120, 255)};
  for (std::size_t index = 0; index < zones.size(); ++index) {
    const auto& polygon = zones[index].polygon;
    if (polygon.size() < 3) {
      continue;
    }
    std::vector<cv::Point> points;
    points.reserve(polygon.size());
    for (const auto& point : polygon) {
      points.emplace_back(
          static_cast<int>(std::lround(static_cast<double>(point.x) * frame.cols)),
          static_cast<int>(std::lround(static_cast<double>(point.y) * frame.rows)));
    }
    cv::polylines(frame, points, /*isClosed=*/true, kZoneColors[index % kZoneColors.size()], 2,
                  cv::LINE_AA);
  }

  evidence::OverlayOptions options;
  options.draw_boxes = true;
  options.draw_labels = true;
  options.camera_name = camera_name;
  options.font_scale = std::max(0.35, static_cast<double>(frame.cols) / 1600.0);
  options.line_thickness = 2;
  const auto local = core::format_local_ms(wall_ms, site_timezone);
  if (local) {
    std::string text = local.value();
    if (text.size() >= 19U) {
      text[10] = ' ';
      text.resize(19);
    }
    options.timestamp_text = std::move(text);
  }
  evidence::render_overlay(frame, evidence::overlay_boxes_from_tracks(tracks), options);
  const evidence::EncodedJpeg encoded = evidence::encode_jpeg(frame, 78);
  if (!encoded.ok || encoded.bytes.empty()) {
    return {};
  }
  return std::string(reinterpret_cast<const char*>(encoded.bytes.data()), encoded.bytes.size());
}

}  // namespace sentinel::api
