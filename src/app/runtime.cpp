#include "app/runtime.hpp"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "alert/alert_config.hpp"
#include "alert/alert_dispatcher.hpp"
#include "app/camera_runner.hpp"
#include "app/cli.hpp"
#include "app/evidence_config.hpp"
#include "app/inference_router.hpp"
#include "app/runtime_config.hpp"
#include "app/vision_config.hpp"
#include "core/config.hpp"
#include "core/env.hpp"
#include "core/logging.hpp"
#include "core/redact.hpp"
#include "core/result.hpp"
#include "core/version.hpp"
#include "evidence/evidence_service.hpp"
#include "store/alert_repo.hpp"
#include "store/event_repo.hpp"
#include "store/health_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"
#include "store/system_event_repo.hpp"
#include "vision/detector_model.hpp"
#include "vision/inference.hpp"
#include "vision/onnx_runtime_backend.hpp"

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

// Resolves a relative model path against the working directory, the data
// directory (packaged layout <data-dir>/models/...) or the config directory.
void resolve_model_path(VisionPipelineConfig& config, const std::filesystem::path& config_path,
                        const std::filesystem::path& data_dir) {
  if (!config.model.model_path.is_relative()) {
    return;
  }
  const std::filesystem::path relative = config.model.model_path;
  std::vector<std::filesystem::path> candidates{relative};
  if (!data_dir.empty()) {
    candidates.push_back(data_dir / relative);
  }
  candidates.push_back(config_path.parent_path() / relative);
  for (const auto& candidate : candidates) {
    std::error_code ec;
    if (std::filesystem::exists(candidate, ec)) {
      config.model.model_path = candidate;
      return;
    }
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
  std::unique_ptr<store::EventRepo> event_repo;
  std::unique_ptr<store::SystemEventRepo> system_event_repo;
  std::unique_ptr<store::AlertRepo> alert_repo;
  std::unique_ptr<alert::AlertDispatcher> alert_dispatcher;
  std::unique_ptr<evidence::EvidenceService> evidence_service;
  std::unique_ptr<InferenceResultRouter> inference_router;
  std::vector<std::unique_ptr<vision::InferenceService>> inference_services;
  std::vector<std::shared_ptr<vision::DetectorModel>> models;
  std::vector<std::shared_ptr<VisionPipelineConfig>> pipeline_configs;
  std::vector<std::unique_ptr<CameraRunner>> runners;
  bool running = false;

  void release_analysis_resources() {
    if (evidence_service) {
      evidence_service->stop();
      evidence_service.reset();
    }
    if (alert_dispatcher) {
      alert_dispatcher->stop();
      alert_dispatcher.reset();
    }
    alert_repo.reset();
    for (auto& service : inference_services) {
      if (service) {
        service->stop();
      }
    }
    inference_services.clear();
    inference_router.reset();
    event_repo.reset();
    pipeline_configs.clear();
    models.clear();
  }

  void fail_start(std::string& error, int& exit_code, int code, std::string message) {
    if (logger != nullptr) {
      logger->error("app", "runtime startup failed", {{"detail", message}});
      logger->flush();
    }
    error = std::move(message);
    exit_code = code;
    runners.clear();
    release_analysis_resources();
    health_repo.reset();
    system_event_repo.reset();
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
  const core::Result<EvidenceRuntimeConfig> evidence_config =
      parse_evidence_runtime_config(*document);
  if (!evidence_config) {
    s.fail_start(error, exit_code, kExitConfigInvalid,
                 "invalid evidence configuration: " + evidence_config.error().describe());
    return false;
  }
  const core::Result<alert::AlertRuntimeConfig> alert_config =
      alert::parse_alert_runtime_config(*document, s.options.env_lookup);
  if (!alert_config) {
    s.fail_start(error, exit_code, kExitConfigInvalid,
                 "invalid alert configuration: " + alert_config.error().describe());
    return false;
  }

  // Vision + rule pipeline configuration per enabled camera.
  s.pipeline_configs.clear();
  for (const CameraRuntimeConfig& camera : runtime_config.value().cameras) {
    core::Result<VisionPipelineConfig> parsed =
        parse_vision_pipeline_config(*document, {}, camera.id);
    if (!parsed) {
      s.fail_start(error, exit_code, kExitConfigInvalid,
                   "invalid configuration for camera '" + camera.id +
                       "': " + parsed.error().describe());
      return false;
    }
    auto pipeline_config = std::make_shared<VisionPipelineConfig>(std::move(parsed.value()));
    resolve_model_path(*pipeline_config, s.options.config_path, s.options.data_dir);
    s.pipeline_configs.push_back(std::move(pipeline_config));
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
  s.event_repo = std::make_unique<store::EventRepo>(*s.db);
  s.system_event_repo = std::make_unique<store::SystemEventRepo>(*s.db);
  s.alert_repo = std::make_unique<store::AlertRepo>(*s.db);

  // 5. Redacted effective config snapshot (best effort).
  write_active_config(s.options.data_dir / "configs" / "active.json", *document, *s.logger);

  // 6. Shared detector models + inference services (one per distinct model).
  s.inference_router = std::make_unique<InferenceResultRouter>();
  s.inference_services.clear();
  s.models.clear();
  std::vector<vision::InferenceService*> camera_services(runtime_config.value().cameras.size(),
                                                         nullptr);
  try {
    std::map<std::string, std::shared_ptr<vision::DetectorModel>> models_by_key;
    std::map<std::string, vision::InferenceService*> service_by_model;
    for (std::size_t i = 0; i < runtime_config.value().cameras.size(); ++i) {
      const VisionPipelineConfig& cfg = *s.pipeline_configs[i];
      const vision::ModelSpec& spec = cfg.model;
      if (spec.input_size.size() != 2) {
        s.fail_start(error, exit_code, kExitStartupFailed,
                     "invalid model input size for camera '" +
                         runtime_config.value().cameras[i].id + "'");
        return false;
      }
      const std::string key =
          spec.model_id + "|" + spec.model_path.string() + "|" + spec.expected_sha256 + "|" +
          std::string(vision::model_family_name(spec.family)) + "|" +
          std::to_string(spec.input_size[0]) + "x" + std::to_string(spec.input_size[1]) + "|" +
          spec.input_name + "|" + std::to_string(static_cast<int>(spec.color_order)) +
          std::to_string(static_cast<int>(spec.normalization)) +
          std::to_string(static_cast<int>(spec.layout));
      std::shared_ptr<vision::DetectorModel> model;
      const auto model_it = models_by_key.find(key);
      if (model_it != models_by_key.end()) {
        model = model_it->second;
      } else {
        auto loaded = vision::DetectorModel::load(spec, cfg.model_options);
        if (!loaded) {
          s.fail_start(error, exit_code, kExitStartupFailed,
                       "cannot load detector model for camera '" +
                           runtime_config.value().cameras[i].id + "': " +
                           loaded.error().describe());
          return false;
        }
        model = loaded.value();
        models_by_key.emplace(key, model);
        s.models.push_back(model);
      }
      auto service_it = service_by_model.find(key);
      if (service_it == service_by_model.end()) {
        vision::InferenceServiceOptions service_options;
        service_options.workers = std::max(1, cfg.inference_workers);
        service_options.max_queue_depth =
            static_cast<std::size_t>(std::max(1, cfg.inference_max_queue_depth));
        service_options.metrics = &s.metrics;
        InferenceResultRouter* router = s.inference_router.get();
        service_options.on_result = [router](vision::InferenceResult result) {
          router->push(std::move(result));
        };
        auto service = std::make_unique<vision::InferenceService>(
            [model]() { return std::make_unique<vision::OnnxRuntimeBackend>(model); },
            std::move(service_options));
        service->start();
        vision::InferenceService* raw_service = service.get();
        s.inference_services.push_back(std::move(service));
        service_it = service_by_model.emplace(key, raw_service).first;
      }
      camera_services[i] = service_it->second;
    }
  } catch (const std::exception& ex) {
    s.fail_start(error, exit_code, kExitStartupFailed,
                 std::string("cannot start inference service: ") + ex.what());
    return false;
  }

  // 7. One supervised media source + analysis pipeline per enabled camera.
  CameraRunnerOptions camera_options;
  camera_options.env_lookup = s.options.env_lookup;
  camera_options.media_child_executable = s.options.media_child_executable;
  camera_options.health_row_interval_ms = 1000;
  camera_options.decode_log_interval_ms = 5000;
  camera_options.graceful_stop_ms = 500;
  camera_options.inference_router = s.inference_router.get();

  // 6a. Alert outbox dispatcher: Telegram/webhook channels with retries
  // (Section 6.12).
  {
    alert::AlertDispatcherOptions alert_options;
    alert_options.site_name = alert_config.value().site_name;
    alert_options.site_timezone = alert_config.value().site_timezone;
    alert_options.data_dir = s.options.data_dir;
    alert_options.config = alert_config.value();
    alert_options.alert_repo = s.alert_repo.get();
    alert_options.event_repo = s.event_repo.get();
    alert_options.system_event_repo = s.system_event_repo.get();
    alert_options.metrics = &s.metrics;
    alert_options.logger = s.logger.get();
    s.alert_dispatcher = std::make_unique<alert::AlertDispatcher>(std::move(alert_options));
    const core::Status alert_started = s.alert_dispatcher->start();
    if (!alert_started) {
      s.fail_start(error, exit_code, kExitStartupFailed,
                   "cannot start alert dispatcher: " + alert_started.error().describe());
      return false;
    }
  }

  // 6b. Evidence service: ring buffers, snapshots, clip assembly, startup
  // recovery, retention and disk watermarks (Section 6.11).
  {
    evidence::EvidenceServiceOptions evidence_options;
    evidence_options.data_dir = s.options.data_dir;
    evidence_options.site_timezone = evidence_config.value().site_timezone;
    evidence_options.settings = evidence_config.value().settings;
    evidence_options.event_repo = s.event_repo.get();
    evidence_options.system_event_repo = s.system_event_repo.get();
    evidence_options.metrics = &s.metrics;
    evidence_options.logger = s.logger.get();
    alert::AlertDispatcher* dispatcher = s.alert_dispatcher.get();
    evidence_options.on_clip_ready = [dispatcher](const std::string& event_id,
                                                   const std::string&) {
      if (dispatcher != nullptr) {
        dispatcher->on_clip_ready(event_id);
      }
    };
    s.evidence_service =
        std::make_unique<evidence::EvidenceService>(std::move(evidence_options));
    for (const auto& camera : evidence_config.value().cameras) {
      s.evidence_service->configure_camera(camera);
    }
    const core::Status evidence_started = s.evidence_service->start();
    if (!evidence_started) {
      s.fail_start(error, exit_code, kExitStartupFailed,
                   "cannot start evidence service: " + evidence_started.error().describe());
      return false;
    }
    camera_options.evidence_service = s.evidence_service.get();
    camera_options.alert_dispatcher = s.alert_dispatcher.get();
    camera_options.site_timezone = evidence_config.value().site_timezone;
  }

  s.runners.clear();
  s.runners.reserve(runtime_config.value().cameras.size());
  for (std::size_t i = 0; i < runtime_config.value().cameras.size(); ++i) {
    camera_options.pipeline_config = s.pipeline_configs[i];
    camera_options.inference_service = camera_services[i];
    camera_options.event_repo = s.event_repo.get();
    auto runner = std::make_unique<CameraRunner>(runtime_config.value().cameras[i],
                                                 camera_options, s.metrics, *s.logger,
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
  s.release_analysis_resources();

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
  s.system_event_repo.reset();
  s.db.reset();
  s.logger.reset();
  s.running = false;
}

bool Runtime::running() const { return impl_->running; }

core::MetricsRegistry& Runtime::metrics() { return impl_->metrics; }

const std::filesystem::path& Runtime::data_dir() const { return impl_->options.data_dir; }

}  // namespace sentinel::app
