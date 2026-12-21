#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <opencv2/core/mat.hpp>

#include "track/tracker.hpp"

namespace sentinel::api {

struct PreviewFrame {
  std::string jpeg;
  std::int64_t captured_wall_ms = 0;
};

// Bounded in-memory cache of the latest annotated preview JPEG per camera
// (Section 6.15). Cameras only publish previews while a viewer has requested
// one recently (PreviewHub::wanted); entries stay below ~100 KB each.
class PreviewHub {
 public:
  explicit PreviewHub(std::function<std::int64_t()> mono_ms = {});

  void publish(std::string_view camera_id, std::string jpeg, std::int64_t captured_wall_ms);
  [[nodiscard]] std::optional<PreviewFrame> get(std::string_view camera_id);
  [[nodiscard]] bool wanted(std::string_view camera_id) const;
  void remove_camera(std::string_view camera_id);
  void clear();

 private:
  struct Entry {
    std::string jpeg;
    std::int64_t captured_wall_ms = 0;
    std::int64_t last_request_mono_ms = -1'000'000'000;
  };

  std::function<std::int64_t()> mono_ms_;
  mutable std::mutex mutex_;
  std::map<std::string, Entry> entries_;
};

// Renders a low-FPS preview frame: zone polygons + track boxes/labels +
// camera/time banner, downscaled to max_width and JPEG-encoded. Returns an
// empty string on invalid input/encode failure.
std::string render_preview_jpeg(const cv::Mat& bgr, const std::vector<track::Track>& tracks,
                                const std::vector<track::ZoneDefinition>& zones,
                                const std::string& camera_name, std::int64_t wall_ms,
                                std::string_view site_timezone, int max_width = 960);

}  // namespace sentinel::api
