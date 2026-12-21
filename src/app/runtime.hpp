#pragma once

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
  // Resolves stream.url_env names (empty = process environment). Injectable
  // for tests.
  std::function<std::string(std::string_view)> env_lookup;
};

// Minimal Phase 1 runtime (Sections 6.1 / 10.2): loads and validates the site
// configuration, prepares the data directory layout, logging, SQLite schema
// and the camera_health table, writes the redacted effective config snapshot
// and supervises one media source per enabled camera on its own thread.
//
// start() does not block: main() installs stop handlers, waits for
// stop_requested(), then calls stop(). stop() joins camera threads (flushing
// final health snapshots), checkpoints the WAL and closes the database.
class Runtime {
 public:
  explicit Runtime(RuntimeOptions options);
  ~Runtime();

  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;

  // Returns false on failure. `error` holds a JSON validation report when the
  // configuration is unreadable/invalid (exit_code = kExitConfigInvalid), or a
  // human-readable message for data-dir/DB/logging startup failures
  // (exit_code = kExitStartupFailed).
  bool start(std::string& error, int& exit_code);
  void stop();

  [[nodiscard]] bool running() const;
  [[nodiscard]] core::MetricsRegistry& metrics();
  [[nodiscard]] const std::filesystem::path& data_dir() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace sentinel::app
