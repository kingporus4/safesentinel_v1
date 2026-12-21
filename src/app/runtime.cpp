#include "app/runtime.hpp"

#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/camera_runner.hpp"
#include "app/cli.hpp"
#include "app/runtime_config.hpp"
#include "core/config.hpp"
#include "core/env.hpp"
#include "core/logging.hpp"
#include "core/redact.hpp"
#include "core/result.hpp"
#include "core/version.hpp"
#include "store/health_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"

namespace sentinel::app {
namespace {

bool ensure_data_layout(const std::filesystem::path& data_dir, std::string& error) {
  const std::filesystem::path directories[] = {
      data_dir,
      data_dir / "logs",
      data_dir / "tmp",
      data_dir / "snapshots",
      data_dir / "clips",
      data_dir / "configs" / "history",
      data_dir / "models",
  };
  for (const auto& directory : directories) {
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) {
      error = "cannot create data directory '" + directory.string() + "': " + ec.message();
      return false;
    }
  }
  return true;
}

void write_active_config(const std::filesystem::path& path, const nlohmann::json& document,
                         core::Logger& logger) {
  try {
    const nlohmann::json redacted = core::redact::json_copy(document);
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
      logger.warn("config", "cannot write active config snapshot",
                  {{"error_code", "io_error"}, {"path", path.string()}});
      return;
    }
    stream << redacted.dump(2) << '\n';
    if (!stream.good()) {
      logger.warn("config", "failed to write active config snapshot",
                  {{"error_code", "io_error"}, {"path", path.string()}});
    }
  } catch (const std::exception& error) {
    logger.warn("config", "failed to write active config snapshot",
                {{"error_code", "io_error"}, {"detail", error.what()}});
  }
}

}  // namespace

struct Runtime::Impl {
  explicit Impl(RuntimeOptions opts) : options(std::move(opts)) {
    if (!options.env_lookup) {
      options.env_lookup = [](std::string_view name) {
        return core::read_env(name).value_or(std::string{});
      };
    }
  }

  RuntimeOptions options;
  core::MetricsRegistry metrics;
  std::unique_ptr<core::Logger> logger;
  std::unique_ptr<store::Database> db;
  std::unique_ptr<store::HealthRepo> health_repo;
  std::vector<std::unique_ptr<CameraRunner>> runners;
  bool running = false;

  void fail_start(std::string& error, int& exit_code, int code, std::string message) {
    if (logger != nullptr) {
      logger->error("app", "runtime startup failed", {{"detail", message}});
      logger->flush();
    }
    error = std::move(message);
    exit_code = code;
    runners.clear();
    health_repo.reset();
    if (db != nullptr) {
      (void)db->close();
      db.reset();
    }
    logger.reset();
    running = false;
  }
};

Runtime::Runtime(RuntimeOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}

Runtime::~Runtime() { stop(); }

bool Runtime::start(std::string& error, int& exit_code) {
  Impl& s = *impl_;
  exit_code = kExitOk;
  error.clear();
  if (s.running) {
    return true;
  }

  // 1. Load + validate the site configuration (Section 7.2).
  core::config::ValidationReport report;
  std::optional<nlohmann::json> document;
  const core::Result<std::string> text = core::config::read_config_text(s.options.config_path);
  if (!text) {
    report.add_error("", std::string(core::to_string(text.error().code)), text.error().describe());
  } else {
    const core::Result<nlohmann::json> parsed =
        core::config::parse_json(text.value(), s.options.config_path.string());
    if (!parsed) {
      report.add_error("", std::string(core::to_string(parsed.error().code)),
                       parsed.error().describe());
    } else {
      report = core::config::validate(parsed.value());
      if (report.ok()) {
        document = parsed.value();
      }
    }
  }
  if (!document.has_value()) {
    s.fail_start(error, exit_code, kExitConfigInvalid,
                 core::config::report_to_json(report).dump(2));
    return false;
  }

  const core::Result<RuntimeConfig> runtime_config = parse_runtime_config(*document);
  if (!runtime_config) {
    s.fail_start(error, exit_code, kExitConfigInvalid,
                 "invalid configuration: " + runtime_config.error().describe());
    return false;
  }

  // 2. Data directory layout (Section 7.1).
  std::string layout_error;
  if (!ensure_data_layout(s.options.data_dir, layout_error)) {
    s.fail_start(error, exit_code, kExitStartupFailed, layout_error);
    return false;
  }

  // 3. Structured logging (Section 6.16).
  try {
    core::Logger::Options logger_options;
    logger_options.log_dir = (s.options.data_dir / "logs").string();
    logger_options.file_name = "sentinel.log";
    logger_options.console = s.options.console_logging;
    logger_options.default_level = core::LogLevel::info;
    s.logger = std::make_unique<core::Logger>(logger_options);
  } catch (const std::exception& ex) {
    s.fail_start(error, exit_code, kExitStartupFailed,
                 std::string("cannot initialize logging: ") + ex.what());
    return false;
  }

  s.logger->info("app", "runtime starting",
                 {{"config_path", s.options.config_path.string()},
                  {"data_dir", s.options.data_dir.string()},
                  {"version", core::version::full_version_string()}});

  // 4. SQLite + migrations + integrity check (Sections 7.4 / 10.2).
  const std::filesystem::path db_path = s.options.data_dir / "sentinel.db";
  core::Result<store::Database> opened = store::Database::open(db_path);
  if (!opened) {
    s.fail_start(error, exit_code, kExitStartupFailed,
                 "cannot open database '" + db_path.string() + "': " + opened.error().describe());
    return false;
  }
  s.db = std::make_unique<store::Database>(std::move(opened.value()));
  const core::Result<store::MigrationResult> migrated = store::migrate(*s.db);
  if (!migrated) {
    s.fail_start(error, exit_code, kExitStartupFailed,
                 "database migration failed: " + migrated.error().describe());
    return false;
  }
  const core::Status checked = s.db->quick_check();
  if (!checked) {
    s.fail_start(error, exit_code, kExitStartupFailed,
                 "database integrity check failed: " + checked.error().describe());
    return false;
  }
  s.health_repo = std::make_unique<store::HealthRepo>(*s.db);

  // 5. Redacted effective config snapshot (best effort).
  write_active_config(s.options.data_dir / "configs" / "active.json", *document, *s.logger);

  // 6. One supervised media source per enabled camera.
  CameraRunnerOptions camera_options;
  camera_options.env_lookup = s.options.env_lookup;
  camera_options.media_child_executable = s.options.media_child_executable;
  camera_options.health_row_interval_ms = 1000;
  camera_options.decode_log_interval_ms = 5000;
  camera_options.graceful_stop_ms = 500;

  s.runners.clear();
  s.runners.reserve(runtime_config.value().cameras.size());
  for (const CameraRuntimeConfig& camera : runtime_config.value().cameras) {
    auto runner = std::make_unique<CameraRunner>(camera, camera_options, s.metrics, *s.logger,
                                                 *s.health_repo);
    runner->start();
    s.runners.push_back(std::move(runner));
  }
  s.running = true;
  s.logger->info("app", "runtime ready",
                 {{"cameras_enabled", runtime_config.value().cameras.size()},
                  {"analysis_fps", runtime_config.value().analysis_fps},
                  {"evidence_fps", runtime_config.value().evidence_fps}});
  return true;
}

void Runtime::stop() {
  Impl& s = *impl_;
  if (!s.running) {
    return;
  }
  if (s.logger != nullptr) {
    s.logger->info("app", "runtime stopping");
  }
  for (auto& runner : s.runners) {
    if (runner) {
      runner->request_stop();
    }
  }
  for (auto& runner : s.runners) {
    if (runner) {
      runner->join();
    }
  }
  s.runners.clear();

  if (s.db != nullptr) {
    const core::Status checkpoint = s.db->exec("PRAGMA wal_checkpoint(TRUNCATE)");
    if (!checkpoint && s.logger != nullptr) {
      s.logger->warn("app", "WAL checkpoint failed",
                     {{"error_code", "db_error"}, {"detail", checkpoint.error().describe()}});
    }
    const core::Status closed = s.db->close();
    if (!closed && s.logger != nullptr) {
      s.logger->warn("app", "failed to close database",
                     {{"error_code", "db_error"}, {"detail", closed.error().describe()}});
    }
  }
  if (s.logger != nullptr) {
    s.logger->info("app", "runtime stopped");
    s.logger->flush();
  }
  s.health_repo.reset();
  s.db.reset();
  s.logger.reset();
  s.running = false;
}

bool Runtime::running() const { return impl_->running; }

core::MetricsRegistry& Runtime::metrics() { return impl_->metrics; }

const std::filesystem::path& Runtime::data_dir() const { return impl_->options.data_dir; }

}  // namespace sentinel::app
