#include "app/runtime.hpp"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <nlohmann/json.hpp>

#include "alert/alert_config.hpp"
#include "alert/alert_dispatcher.hpp"
#include "api/api_context.hpp"
#include "api/auth_service.hpp"
#include "api/config_service.hpp"
#include "api/http_server.hpp"
#include "api/preview_hub.hpp"
#include "app/camera_runner.hpp"
#include "app/cli.hpp"
#include "app/evidence_config.hpp"
#include "app/inference_router.hpp"
#include "app/runtime_config.hpp"
#include "app/vision_config.hpp"
#include "baseline/baseline_config.hpp"
#include "baseline/baseline_service.hpp"
#include "core/config.hpp"
#include "core/crypto.hpp"
#include "core/env.hpp"
#include "core/logging.hpp"
#include "core/redact.hpp"
#include "core/result.hpp"
#include "core/secrets.hpp"
#include "core/time.hpp"
#include "core/version.hpp"
#include "evidence/evidence_service.hpp"
#include "store/alert_repo.hpp"
#include "store/auth_repo.hpp"
#include "store/config_repo.hpp"
#include "store/event_repo.hpp"
#include "store/health_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"
#include "store/system_event_repo.hpp"
#include "verify/verification_config.hpp"
#include "verify/verification_service.hpp"
#include "vision/detector_model.hpp"
#include "vision/inference.hpp"
#include "vision/onnx_runtime_backend.hpp"

namespace sentinel::app {
namespace {

using nlohmann::json;

bool ensure_data_layout(const std::filesystem::path& data_dir, std::string& error) {
  const std::filesystem::path directories[] = {
      data_dir,
      data_dir / "logs",
      data_dir / "tmp",
      data_dir / "snapshots",
      data_dir / "clips",
      data_dir / "backup",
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

std::filesystem::path executable_directory() {
#ifdef _WIN32
  wchar_t buffer[MAX_PATH];
  const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
  if (length > 0 && length < MAX_PATH) {
    return std::filesystem::path(std::wstring(buffer, length)).parent_path();
  }
#else
  std::error_code ec;
  const std::filesystem::path target = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (!ec) {
    return target.parent_path();
  }
#endif
  return {};
}

std::filesystem::path resolve_web_root(const RuntimeOptions& options) {
  if (!options.web_root.empty()) {
    return options.web_root;
  }
  std::error_code ec;
  const std::filesystem::path cwd = std::filesystem::current_path(ec);
  std::vector<std::filesystem::path> candidates;
  if (!ec) {
    candidates.push_back(cwd / "web");
  }
  const std::filesystem::path exe_dir = executable_directory();
  if (!exe_dir.empty()) {
    candidates.push_back(exe_dir / "web");
    candidates.push_back(exe_dir / ".." / "web");
    candidates.push_back(exe_dir / ".." / ".." / "web");
  }
#ifdef SENTINEL_SOURCE_DIR
  candidates.push_back(std::filesystem::path(SENTINEL_SOURCE_DIR) / "web");
#endif
  for (const auto& candidate : candidates) {
    std::error_code dir_ec;
    if (std::filesystem::is_directory(candidate, dir_ec)) {
      return candidate;
    }
  }
  return ec ? std::filesystem::path("web") : cwd / "web";
}

std::string model_key_for(const VisionPipelineConfig& cfg) {
  const vision::ModelSpec& spec = cfg.model;
  return spec.model_id + "|" + spec.model_path.string() + "|" + spec.expected_sha256 + "|" +
         std::string(vision::model_family_name(spec.family)) + "|" +
         std::to_string(spec.input_size.empty() ? 0 : spec.input_size[0]) + "x" +
         std::to_string(spec.input_size.size() > 1 ? spec.input_size[1] : 0) + "|" +
         spec.input_name + "|" + std::to_string(static_cast<int>(spec.color_order)) +
         std::to_string(static_cast<int>(spec.normalization)) +
         std::to_string(static_cast<int>(spec.layout));
}

bool same_stream_settings(const CameraRuntimeConfig& a, const CameraRuntimeConfig& b) {
  return a.url == b.url && a.url_env == b.url_env && a.transport == b.transport &&
         a.width == b.width && a.height == b.height && a.stall_timeout_ms == b.stall_timeout_ms &&
         a.reconnect_backoff_ms == b.reconnect_backoff_ms;
}

int baseline_retention_days(const json& document) {
  const auto retention = document.find("retention");
  if (retention != document.end() && retention->is_object()) {
    const auto days = retention->find("baseline_days");
    if (days != retention->end() && days->is_number_integer()) {
      return std::max(7, days->get<int>());
    }
  }
  return 400;
}

}  // namespace

struct Runtime::Impl {
  explicit Impl(RuntimeOptions opts) : options(std::move(opts)) {
    auto base = options.env_lookup;
    options.env_lookup = [this, base](std::string_view name) {
      std::string value = base ? base(name) : core::read_env(name).value_or(std::string{});
      if (!value.empty()) {
        return value;
      }
      if (secret_store != nullptr) {
        const auto stored = secret_store->get(name);
        if (stored && stored.value().has_value()) {
          return *stored.value();
        }
      }
      return value;
    };
  }

  RuntimeOptions options;
  core::MetricsRegistry metrics;
  std::unique_ptr<core::Logger> logger;
  std::unique_ptr<store::Database> db;
  std::unique_ptr<store::HealthRepo> health_repo;
  std::unique_ptr<store::EventRepo> event_repo;
  std::unique_ptr<store::SystemEventRepo> system_event_repo;
  std::unique_ptr<store::AlertRepo> alert_repo;
  std::unique_ptr<store::AuthRepo> auth_repo;
  std::unique_ptr<store::ConfigRepo> config_repo;
  std::unique_ptr<core::SecretStore> secret_store;
  std::unique_ptr<api::AuthService> auth_service;
  std::unique_ptr<api::ConfigService> config_service;
  std::unique_ptr<api::PreviewHub> preview_hub;
  std::unique_ptr<api::ApiServer> api_server;
  std::unique_ptr<alert::AlertDispatcher> alert_dispatcher;
  std::unique_ptr<evidence::EvidenceService> evidence_service;
  std::unique_ptr<baseline::BaselineService> baseline_service;
  std::unique_ptr<verify::VerificationService> verification_service;
  std::unique_ptr<InferenceResultRouter> inference_router;
  std::map<std::string, std::unique_ptr<vision::InferenceService>> services_by_key;
  std::map<std::string, std::shared_ptr<vision::DetectorModel>> models_by_key;
  std::map<std::string, std::unique_ptr<CameraRunner>> runners;
  std::set<std::string> evidence_cameras;
  RuntimeConfig current_runtime_config;
  std::vector<std::shared_ptr<VisionPipelineConfig>> pipeline_configs;
  bool running = false;

  CameraRunnerOptions base_camera_options() const {
    CameraRunnerOptions camera_options;
    camera_options.env_lookup = options.env_lookup;
    camera_options.media_child_executable = options.media_child_executable;
    camera_options.health_row_interval_ms = 1000;
    camera_options.decode_log_interval_ms = 5000;
    camera_options.graceful_stop_ms = 500;
    camera_options.inference_router = inference_router.get();
    camera_options.event_repo = event_repo.get();
    camera_options.evidence_service = evidence_service.get();
    camera_options.alert_dispatcher = alert_dispatcher.get();
    camera_options.preview_hub = preview_hub.get();
    camera_options.baseline_service = baseline_service.get();
    camera_options.verification_service = verification_service.get();
    camera_options.site_timezone = "UTC";
    return camera_options;
  }

  void release_runtime_resources() {
    if (api_server) {
      api_server->stop();
      api_server.reset();
    }
    for (auto& [id, runner] : runners) {
      if (runner) {
        runner->request_stop();
      }
    }
    for (auto& [id, runner] : runners) {
      if (runner) {
        runner->join();
      }
    }
    runners.clear();
    if (baseline_service) {
      baseline_service->stop();
      baseline_service.reset();
    }
    if (verification_service) {
      verification_service->stop();
      verification_service.reset();
    }
    if (evidence_service) {
      evidence_service->stop();
      evidence_service.reset();
    }
    if (alert_dispatcher) {
      alert_dispatcher->stop();
      alert_dispatcher.reset();
    }
    for (auto& [key, service] : services_by_key) {
      if (service) {
        service->stop();
      }
    }
    services_by_key.clear();
    models_by_key.clear();
    inference_router.reset();
    pipeline_configs.clear();
    preview_hub.reset();
    alert_repo.reset();
    event_repo.reset();
  }

  void release_services() {
    config_service.reset();
    auth_service.reset();
    auth_repo.reset();
    config_repo.reset();
    secret_store.reset();
    health_repo.reset();
    system_event_repo.reset();
  }

  void fail_start(std::string& error, int& exit_code, int code, std::string message) {
    if (logger != nullptr) {
      logger->error("app", "runtime startup failed", {{"detail", message}});
      logger->flush();
    }
    error = std::move(message);
    exit_code = code;
    release_runtime_resources();
    release_services();
    if (db != nullptr) {
      (void)db->close();
      db.reset();
    }
    logger.reset();
    running = false;
  }

  // Extra runtime-level validation used by POST /api/config/validate and
  // /apply (parses sub-configs and resolves model paths without loading).
  core::Status validate_config_extra(const json& document) {
    const auto runtime_config = parse_runtime_config(document);
    if (!runtime_config) {
      return core::Status::error(core::ErrorCode::validation_error,
                                 runtime_config.error().message, "runtime_config");
    }
    const auto evidence_config = parse_evidence_runtime_config(document);
    if (!evidence_config) {
      return core::Status::error(core::ErrorCode::validation_error,
                                 evidence_config.error().message, "evidence_config");
    }
    const auto baseline_config = baseline::parse_baseline_config(document);
    if (!baseline_config) {
      return core::Status::error(core::ErrorCode::validation_error,
                                 baseline_config.error().message, "baseline_config");
    }
    const auto verification_config =
        verify::parse_verification_config(document, options.env_lookup);
    if (!verification_config) {
      return core::Status::error(core::ErrorCode::validation_error,
                                 verification_config.error().message, "verification_config");
    }
    const auto alert_config = alert::parse_alert_runtime_config(document, options.env_lookup);
    if (!alert_config) {
      return core::Status::error(core::ErrorCode::validation_error, alert_config.error().message,
                                 "alert_config");
    }
    for (const auto& camera : runtime_config.value().cameras) {
      auto parsed = parse_vision_pipeline_config(document, {}, camera.id);
      if (!parsed) {
        return core::Status::error(core::ErrorCode::validation_error,
                                   "camera '" + camera.id + "': " + parsed.error().message,
                                   "vision_config");
      }
      VisionPipelineConfig cfg = std::move(parsed.value());
      resolve_model_path(cfg, options.config_path, options.data_dir);
      if (cfg.model.input_size.size() != 2) {
        return core::Status::error(core::ErrorCode::validation_error,
                                   "camera '" + camera.id + "' has an invalid model input size",
                                   "vision_config");
      }
    }
    return core::Status::success();
  }

  // Validates, prepares models/services, reconfigures evidence/alerts and
  // hot-reloads camera runners. On failure the running state is untouched.
  core::Status apply_config(const json& document) {
    const auto runtime_config = parse_runtime_config(document);
    if (!runtime_config) {
      return core::Status::error(core::ErrorCode::validation_error,
                                 runtime_config.error().message, "runtime_config");
    }
    const auto evidence_config = parse_evidence_runtime_config(document);
    if (!evidence_config) {
      return core::Status::error(core::ErrorCode::validation_error,
                                 evidence_config.error().message, "evidence_config");
    }
    const auto baseline_config = baseline::parse_baseline_config(document);
    if (!baseline_config) {
      return core::Status::error(core::ErrorCode::validation_error,
                                 baseline_config.error().message, "baseline_config");
    }
    const auto verification_config =
        verify::parse_verification_config(document, options.env_lookup);
    if (!verification_config) {
      return core::Status::error(core::ErrorCode::validation_error,
                                 verification_config.error().message, "verification_config");
    }
    auto alert_config = alert::parse_alert_runtime_config(document, options.env_lookup);
    if (!alert_config) {
      return core::Status::error(core::ErrorCode::validation_error, alert_config.error().message,
                                 "alert_config");
    }
    std::vector<std::shared_ptr<VisionPipelineConfig>> new_pipelines;
    new_pipelines.reserve(runtime_config.value().cameras.size());
    for (const auto& camera : runtime_config.value().cameras) {
      auto parsed = parse_vision_pipeline_config(document, {}, camera.id);
      if (!parsed) {
        return core::Status::error(core::ErrorCode::validation_error,
                                   "camera '" + camera.id + "': " + parsed.error().message,
                                   "vision_config");
      }
      auto pipeline = std::make_shared<VisionPipelineConfig>(std::move(parsed.value()));
      resolve_model_path(*pipeline, options.config_path, options.data_dir);
      if (pipeline->model.input_size.size() != 2) {
        return core::Status::error(core::ErrorCode::validation_error,
                                   "camera '" + camera.id + "' has an invalid model input size",
                                   "vision_config");
      }
      new_pipelines.push_back(std::move(pipeline));
    }
    std::map<std::string, baseline::BaselineCameraConfig> baseline_cameras;
    std::set<std::string> enabled_camera_ids;
    for (std::size_t i = 0; i < new_pipelines.size(); ++i) {
      baseline_cameras.emplace(runtime_config.value().cameras[i].id, new_pipelines[i]->baseline);
      enabled_camera_ids.insert(runtime_config.value().cameras[i].id);
    }
    // Disabled cameras still appear in the baseline coverage view as
    // "disabled" so operators can see their configured zone/class profiles.
    if (const auto cameras_json = document.find("cameras");
        cameras_json != document.end() && cameras_json->is_array()) {
      for (const auto& entry : *cameras_json) {
        if (!entry.is_object() || !entry.contains("id") || !entry.at("id").is_string()) {
          continue;
        }
        const std::string disabled_id = entry.at("id").get<std::string>();
        if (enabled_camera_ids.find(disabled_id) != enabled_camera_ids.end()) {
          continue;
        }
        auto parsed_disabled = parse_vision_pipeline_config(document, {}, disabled_id);
        if (!parsed_disabled) {
          continue;
        }
        baseline::BaselineCameraConfig camera_baseline =
            std::move(parsed_disabled.value().baseline);
        camera_baseline.config.enabled = false;
        baseline_cameras.emplace(disabled_id, std::move(camera_baseline));
      }
    }

    // Stage missing models and inference services (no mutation on failure).
    std::map<std::string, std::shared_ptr<vision::DetectorModel>> staged_models;
    std::map<std::string, std::unique_ptr<vision::InferenceService>> staged_services;
    std::vector<vision::InferenceService*> camera_services(new_pipelines.size(), nullptr);
    const auto cleanup_staged = [&staged_services]() {
      for (auto& [key, service] : staged_services) {
        static_cast<void>(key);
        if (service) {
          service->stop();
        }
      }
      staged_services.clear();
    };
    try {
      for (std::size_t i = 0; i < new_pipelines.size(); ++i) {
        const VisionPipelineConfig& cfg = *new_pipelines[i];
        const std::string key = model_key_for(cfg);
        const auto existing_service = services_by_key.find(key);
        if (existing_service != services_by_key.end()) {
          camera_services[i] = existing_service->second.get();
          continue;
        }
        std::shared_ptr<vision::DetectorModel> model;
        const auto existing_model = models_by_key.find(key);
        if (existing_model != models_by_key.end()) {
          model = existing_model->second;
        } else {
          const auto staged_model = staged_models.find(key);
          if (staged_model != staged_models.end()) {
            model = staged_model->second;
          } else {
            auto loaded = vision::DetectorModel::load(cfg.model, cfg.model_options);
            if (!loaded) {
              cleanup_staged();
              return core::Status::error(
                  core::ErrorCode::validation_error,
                  "cannot load detector model for camera '" +
                      runtime_config.value().cameras[i].id + "': " + loaded.error().describe(),
                  "vision");
            }
            model = loaded.value();
            staged_models.emplace(key, model);
          }
        }
        vision::InferenceServiceOptions service_options;
        service_options.workers = std::max(1, cfg.inference_workers);
        service_options.max_queue_depth =
            static_cast<std::size_t>(std::max(1, cfg.inference_max_queue_depth));
        service_options.metrics = &metrics;
        InferenceResultRouter* router = inference_router.get();
        service_options.on_result = [router](vision::InferenceResult result) {
          if (router != nullptr) {
            router->push(std::move(result));
          }
        };
        auto service = std::make_unique<vision::InferenceService>(
            [model]() { return std::make_unique<vision::OnnxRuntimeBackend>(model); },
            std::move(service_options));
        service->start();
        camera_services[i] = service.get();
        staged_services.emplace(key, std::move(service));
      }
    } catch (const std::exception& error) {
      cleanup_staged();
      return core::Status::error(core::ErrorCode::internal_error,
                                 std::string("cannot start inference service: ") + error.what(),
                                 "vision");
    }

    // Commit inference maps (new entries only).
    for (auto& [key, model] : staged_models) {
      models_by_key.emplace(key, std::move(model));
    }
    staged_models.clear();
    for (auto& [key, service] : staged_services) {
      services_by_key.emplace(key, std::move(service));
    }
    staged_services.clear();

    const std::string site_timezone = alert_config.value().site_timezone;
    const std::string site_name = alert_config.value().site_name;
    CameraRunnerOptions camera_options = base_camera_options();
    camera_options.site_timezone = site_timezone;

    std::map<std::string, CameraRuntimeConfig> new_cameras;
    for (const auto& camera : runtime_config.value().cameras) {
      new_cameras.emplace(camera.id, camera);
    }
    // Stop runners of cameras that were removed or disabled.
    for (auto it = runners.begin(); it != runners.end();) {
      if (new_cameras.find(it->first) == new_cameras.end()) {
        if (it->second) {
          it->second->request_stop();
          it->second->join();
        }
        if (preview_hub) {
          preview_hub->remove_camera(it->first);
        }
        it = runners.erase(it);
      } else {
        ++it;
      }
    }
    // Baseline profiles: zone geometry/class changes produce new zone hashes
    // and reset affected buckets before runners pick up the new config.
    if (baseline_service) {
      baseline_service->reconfigure(baseline_config.value(), baseline_retention_days(document),
                                    std::move(baseline_cameras), site_timezone);
    }
    if (verification_service) {
      verification_service->reconfigure(verification_config.value(), site_timezone);
    }
    // Reconfigure or (re)start runners.
    for (std::size_t i = 0; i < runtime_config.value().cameras.size(); ++i) {
      const CameraRuntimeConfig& camera = runtime_config.value().cameras[i];
      const std::shared_ptr<VisionPipelineConfig>& pipeline_config = new_pipelines[i];
      vision::InferenceService* service = camera_services[i];
      const CameraRuntimeConfig* old_camera = nullptr;
      for (const auto& candidate : current_runtime_config.cameras) {
        if (candidate.id == camera.id) {
          old_camera = &candidate;
          break;
        }
      }
      const bool stream_changed =
          old_camera == nullptr || !same_stream_settings(*old_camera, camera);
      const auto existing_runner = runners.find(camera.id);
      if (existing_runner != runners.end() && !stream_changed) {
        existing_runner->second->reconfigure(pipeline_config, service, site_timezone);
      } else {
        if (existing_runner != runners.end()) {
          if (existing_runner->second) {
            existing_runner->second->request_stop();
            existing_runner->second->join();
          }
          runners.erase(existing_runner);
        }
        camera_options.pipeline_config = pipeline_config;
        camera_options.inference_service = service;
        auto runner = std::make_unique<CameraRunner>(camera, camera_options, metrics, *logger,
                                                     *health_repo);
        runner->start();
        runners.emplace(camera.id, std::move(runner));
      }
    }

    // Evidence cameras: reconfigure changed contexts, drop removed cameras.
    if (evidence_service) {
      std::set<std::string> new_evidence_ids;
      for (const auto& camera_context : evidence_config.value().cameras) {
        new_evidence_ids.insert(camera_context.camera_id);
        evidence_service->configure_camera(camera_context);
      }
      for (const auto& old_id : evidence_cameras) {
        if (new_evidence_ids.find(old_id) == new_evidence_ids.end()) {
          evidence_service->remove_camera(old_id);
        }
      }
      evidence_cameras = std::move(new_evidence_ids);
    }

    // Alert channels, schedules, bindings and site metadata.
    if (alert_dispatcher) {
      alert_dispatcher->reconfigure(std::move(alert_config.value()), site_name, site_timezone);
    }

    // Prune inference services/models that are no longer referenced.
    std::set<std::string> used_keys;
    for (const auto& pipeline : new_pipelines) {
      used_keys.insert(model_key_for(*pipeline));
    }
    for (auto it = services_by_key.begin(); it != services_by_key.end();) {
      if (used_keys.find(it->first) == used_keys.end()) {
        if (it->second) {
          it->second->stop();
        }
        it = services_by_key.erase(it);
      } else {
        ++it;
      }
    }
    for (auto it = models_by_key.begin(); it != models_by_key.end();) {
      if (used_keys.find(it->first) == used_keys.end()) {
        it = models_by_key.erase(it);
      } else {
        ++it;
      }
    }

    current_runtime_config = runtime_config.value();
    pipeline_configs = std::move(new_pipelines);
    if (logger != nullptr) {
      logger->info("app", "configuration applied",
                   {{"cameras", runners.size()}, {"evidence_cameras", evidence_cameras.size()}});
    }
    return core::Status::success();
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
    if (s.options.env_lookup) {
      core::LogLevel level = core::LogLevel::info;
      if (core::parse_log_level(s.options.env_lookup("SAFE_SENTINEL_LOG_LEVEL"), level)) {
        logger_options.default_level = level;
      }
    }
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
  s.auth_repo = std::make_unique<store::AuthRepo>(*s.db);
  s.config_repo = std::make_unique<store::ConfigRepo>(*s.db);

  // 5. Encrypted secret store (Section 11.4): env names may resolve from
  //    secrets.enc when the process environment does not define them.
  {
    const std::string master_key =
        s.options.env_lookup ? s.options.env_lookup("SAFE_SENTINEL_MASTER_KEY") : std::string{};
    auto secrets = core::SecretStore::open(s.options.data_dir, master_key);
    if (!secrets) {
      s.fail_start(error, exit_code, kExitStartupFailed,
                   "cannot initialize secret store: " + secrets.error().describe());
      return false;
    }
    s.secret_store = std::make_unique<core::SecretStore>(std::move(secrets.value()));
  }

  // 6. Parse runtime-level configuration slices (now with secret fallback).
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
  const core::Result<baseline::BaselineConfig> baseline_config =
      baseline::parse_baseline_config(*document);
  if (!baseline_config) {
    s.fail_start(error, exit_code, kExitConfigInvalid,
                 "invalid baseline configuration: " + baseline_config.error().describe());
    return false;
  }
  const core::Result<verify::VerificationConfig> verification_config =
      verify::parse_verification_config(*document, s.options.env_lookup);
  if (!verification_config) {
    s.fail_start(error, exit_code, kExitConfigInvalid,
                 "invalid verification configuration: " +
                     verification_config.error().describe());
    return false;
  }

  // 7. Authentication/session service (Section 11.2).
  {
    std::string csrf_secret;
    if (const auto stored = s.config_repo->get_setting("csrf_secret");
        stored && stored.value().has_value()) {
      csrf_secret = *stored.value();
    } else {
      const auto generated = core::crypto::random_hex(32);
      if (!generated) {
        s.fail_start(error, exit_code, kExitStartupFailed,
                     "cannot generate CSRF secret: " + generated.error().describe());
        return false;
      }
      csrf_secret = generated.value();
      (void)s.config_repo->set_setting("csrf_secret", csrf_secret,
                                       core::format_utc_ms(core::utc_now_ms()));
    }
    api::AuthService::Options auth_options;
    auth_options.csrf_secret = csrf_secret;
    auth_options.setup_token_override = s.options.env_lookup("SAFE_SENTINEL_SETUP_TOKEN");
    s.auth_service = std::make_unique<api::AuthService>(*s.auth_repo, std::move(auth_options));
  }

  // 8. Configuration lifecycle service (draft/validate/apply/rollback).
  {
    api::ConfigService::Options config_options;
    config_options.config_path = s.options.config_path;
    config_options.data_dir = s.options.data_dir;
    Impl* self = &s;
    config_options.apply_fn = [self](const nlohmann::json& next) {
      return self->apply_config(next);
    };
    config_options.validate_fn = [self](const nlohmann::json& next) {
      return self->validate_config_extra(next);
    };
    s.config_service = std::make_unique<api::ConfigService>(*s.config_repo,
                                                            std::move(config_options));
    const auto version = s.config_service->initialize(*document);
    if (!version) {
      s.fail_start(error, exit_code, kExitStartupFailed,
                   "cannot initialize configuration service: " + version.error().describe());
      return false;
    }
  }

  // 9. Shared inference router, preview cache, alert dispatcher and evidence
  //    service (Sections 6.11, 6.12, 6.15).
  s.inference_router = std::make_unique<InferenceResultRouter>();
  s.preview_hub = std::make_unique<api::PreviewHub>();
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
      s.evidence_cameras.insert(camera.camera_id);
    }
    const core::Status evidence_started = s.evidence_service->start();
    if (!evidence_started) {
      s.fail_start(error, exit_code, kExitStartupFailed,
                   "cannot start evidence service: " + evidence_started.error().describe());
      return false;
    }
  }

  {
    baseline::BaselineServiceOptions baseline_options;
    baseline_options.site_timezone = alert_config.value().site_timezone;
    baseline_options.config = baseline_config.value();
    baseline_options.db = s.db.get();
    baseline_options.metrics = &s.metrics;
    baseline_options.logger = s.logger.get();
    baseline_options.background = true;
    baseline_options.retention_days = baseline_retention_days(*document);
    s.baseline_service =
        std::make_unique<baseline::BaselineService>(std::move(baseline_options));
    const core::Status baseline_started = s.baseline_service->start();
    if (!baseline_started) {
      s.fail_start(error, exit_code, kExitStartupFailed,
                   "cannot start baseline service: " + baseline_started.error().describe());
      return false;
    }
  }
  {
    verify::VerificationServiceOptions verification_options;
    verification_options.data_dir = s.options.data_dir;
    verification_options.site_timezone = alert_config.value().site_timezone;
    verification_options.config = verification_config.value();
    verification_options.event_repo = s.event_repo.get();
    verification_options.metrics = &s.metrics;
    verification_options.logger = s.logger.get();
    alert::AlertDispatcher* dispatcher = s.alert_dispatcher.get();
    verification_options.on_gated_ready =
        [dispatcher](const std::string& event_id) {
          if (dispatcher != nullptr) {
            dispatcher->on_event_confirmed(event_id);
          }
        };
    s.verification_service =
        std::make_unique<verify::VerificationService>(std::move(verification_options));
    const core::Status verification_started = s.verification_service->start();
    if (!verification_started) {
      s.fail_start(error, exit_code, kExitStartupFailed,
                   "cannot start verification service: " +
                       verification_started.error().describe());
      return false;
    }
  }

  // 10. Models, inference services and camera runners (shared hot-reload path).
  {
    const core::Status applied = s.apply_config(*document);
    if (!applied) {
      s.fail_start(error, exit_code, kExitStartupFailed,
                   "cannot apply configuration: " + applied.error().describe());
      return false;
    }
  }

  // 11. Embedded HTTP server and web UI (Sections 6.15 / 18.2).
  if (s.options.http_enabled) {
    api::ApiContext context;
    context.data_dir = s.options.data_dir;
    context.web_root = resolve_web_root(s.options);
    context.version = core::version::full_version_string();
    context.logger = s.logger.get();
    context.metrics = &s.metrics;
    context.db = s.db.get();
    context.event_repo = s.event_repo.get();
    context.alert_repo = s.alert_repo.get();
    context.health_repo = s.health_repo.get();
    context.system_event_repo = s.system_event_repo.get();
    context.alert_dispatcher = s.alert_dispatcher.get();
    context.evidence_service = s.evidence_service.get();
    context.baseline_service = s.baseline_service.get();
    context.verification_service = s.verification_service.get();
    context.auth = s.auth_service.get();
    context.config = s.config_service.get();
    context.previews = s.preview_hub.get();
    context.media_child_executable = s.options.media_child_executable;
    context.env_lookup = s.options.env_lookup;
    context.now_utc_ms = [] { return core::utc_now_ms(); };
    context.mono_now_ms = [] { return core::mono_now_ms(); };
    context.started_mono_ms = core::mono_now_ms();
    api::HttpServerOptions http_options;
    http_options.bind_address = s.options.bind_address;
    http_options.port = s.options.http_port;
    s.api_server = std::make_unique<api::ApiServer>(std::move(context), http_options);
    std::string http_error;
    const core::Status http_started = s.api_server->start(http_error);
    if (!http_started) {
      s.fail_start(error, exit_code, kExitStartupFailed,
                   "cannot start HTTP server: " + http_error);
      return false;
    }
  }

  s.running = true;
  s.logger->info("app", "runtime ready",
                 {{"cameras_enabled", runtime_config.value().cameras.size()},
                  {"analysis_fps", runtime_config.value().analysis_fps},
                  {"evidence_fps", runtime_config.value().evidence_fps},
                  {"http_enabled", s.api_server != nullptr},
                  {"http_port", s.api_server != nullptr ? s.api_server->bound_port() : 0},
                  {"config_version", s.config_service->version()}});
  if (s.auth_service != nullptr && s.auth_service->setup_required()) {
    const int port = s.api_server != nullptr ? s.api_server->bound_port() : s.options.http_port;
    s.logger->warn("auth", "first-run setup required",
                   {{"http_port", port}, {"setup_required", true}});
    if (s.options.console_logging) {
      std::fprintf(stdout,
                   "\nSafe Sentinel first-run setup token: %s\n"
                   "Open http://<host>:%d/ to complete the setup wizard.\n\n",
                   s.auth_service->setup_token().c_str(), port);
      std::fflush(stdout);
    }
  }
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
  s.release_runtime_resources();
  s.release_services();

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
  s.db.reset();
  s.logger.reset();
  s.running = false;
}

bool Runtime::running() const { return impl_->running; }

core::MetricsRegistry& Runtime::metrics() { return impl_->metrics; }

const std::filesystem::path& Runtime::data_dir() const { return impl_->options.data_dir; }

std::string Runtime::setup_token() const {
  const Impl& s = *impl_;
  if (s.auth_service != nullptr && s.auth_service->setup_required()) {
    return s.auth_service->setup_token();
  }
  return {};
}

int Runtime::http_port() const {
  return impl_->api_server != nullptr ? impl_->api_server->bound_port() : 0;
}

}  // namespace sentinel::app
