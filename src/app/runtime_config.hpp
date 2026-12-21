#pragma once

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/result.hpp"

namespace sentinel::app {

// Runtime-relevant view of one enabled camera from a validated site config.
struct CameraRuntimeConfig {
  std::string id;
  std::string name;
  std::string url;      // literal stream.url (empty when url_env is used)
  std::string url_env;  // stream.url_env (empty when url is used)
  std::string transport = "tcp";
  int width = 1280;
  int height = 720;
  int stall_timeout_ms = 8000;
  std::vector<int> reconnect_backoff_ms{1000, 2000, 5000, 10000, 30000};
};

struct RuntimeConfig {
  double analysis_fps = 3.0;
  double evidence_fps = 5.0;
  std::vector<CameraRuntimeConfig> cameras;  // enabled cameras, config order
};

// Extracts the runtime subset of a schema + semantic valid site configuration.
// Only enabled cameras are returned. Missing optional stream fields take the
// locked defaults (1280x720, tcp, 8 s stall, [1,2,5,10,30] s backoff). Second
// based stream values are converted to milliseconds.
core::Result<RuntimeConfig> parse_runtime_config(const nlohmann::json& document);

}  // namespace sentinel::app
