#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/result.hpp"

namespace sentinel::api {

struct CapturedSnapshot {
  std::vector<std::uint8_t> jpeg;
  int width = 0;
  int height = 0;
};

// Captures one JPEG frame from an RTSP URL or recorded file through the
// isolated media child (ADR-001), bounded by `timeout_ms`. Used by the
// camera connection-test and zone-editor snapshot endpoints.
core::Result<CapturedSnapshot> capture_snapshot(const std::string& url,
                                                const std::string& transport, int width,
                                                int height, int timeout_ms,
                                                const std::string& child_executable = {});

}  // namespace sentinel::api
