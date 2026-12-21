#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "core/metrics.hpp"

namespace sentinel::app {

struct RuntimeOptions {
  std::filesystem::path config_path{"configs/sentinel.json"};
  std::filesystem::path data_dir{"data"};
  bool console_logging = true;
  std::string media_child_executable;  // empty = default_media_child_executable()
  // Resolves stream.url_env / alert secret names (empty = process environment
  // with encrypted secrets.enc fallback). Injectable for tests.
  std::function<std::string(std::string_view)> env_lookup;
  // Embedded HTTP server / web UI (Section 6.15). Disabled by default for
  // embedded/test use; `safe-sentinel run` enables it on 0.0.0.0:8080.
  bool http_enabled = false;
  std::string bind_address = "0.0.0.0";
  int http_port = 8080;  // 0 = ephemeral port (tests)
  std::filesystem::path web_root;  // empty = auto-detect (web/ next to exe or cwd)
};

// Runtime (Sections 6.1 / 6.14 / 6.15 / 10.2): loads and validates the site
// configuration, prepares the data directory layout, logging, encrypted secret
// store, SQLite schema, repositories, evidence service, alert dispatcher,
// configuration lifecycle service, authentication and the embedded HTTP
// server, then supervises one media source + analysis pipeline per enabled
// camera.
//
// start() does not block: main() installs stop handlers, waits for
// stop_requested(), then calls stop(). stop() stops the HTTP server first,
// joins camera threads, drains evidence/alert work, checkpoints the WAL and
// closes the database.
class Runtime {
 public:
  explicit Runtime(RuntimeOptions options);
  ~Runtime();

  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;

  // Returns false on failure. `error` holds a JSON validation report when the
  // configuration is unreadable/invalid (exit_code = kExitConfigInvalid), or a
  // human-readable message for startup failures (exit_code = kExitStartupFailed).
  bool start(std::string& error, int& exit_code);
  void stop();

  [[nodiscard]] bool running() const;
  [[nodiscard]] core::MetricsRegistry& metrics();
  [[nodiscard]] const std::filesystem::path& data_dir() const;
  // First-run bootstrap token while no admin exists (empty afterwards).
  [[nodiscard]] std::string setup_token() const;
  // Actual HTTP listening port (0 when the HTTP server is disabled/stopped).
  [[nodiscard]] int http_port() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace sentinel::app
