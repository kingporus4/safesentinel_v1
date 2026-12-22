#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace sentinel::core {
class Logger;
class MetricsRegistry;
}  // namespace sentinel::core

namespace sentinel::store {
class Database;
class EventRepo;
class AlertRepo;
class HealthRepo;
class SystemEventRepo;
}  // namespace sentinel::store

namespace sentinel::alert {
class AlertDispatcher;
}

namespace sentinel::evidence {
class EvidenceService;
}

namespace sentinel::baseline {
class BaselineService;
}

namespace sentinel::verify {
class VerificationService;
}

namespace sentinel::api {

class AuthService;
class ConfigService;
class PreviewHub;

// Services and callbacks exposed to the embedded HTTP API (assembled by the
// runtime; all pointers stay valid for the lifetime of the API server).
struct ApiContext {
  std::filesystem::path data_dir;
  std::filesystem::path web_root;
  std::string version;
  core::Logger* logger = nullptr;
  core::MetricsRegistry* metrics = nullptr;
  store::Database* db = nullptr;
  store::EventRepo* event_repo = nullptr;
  store::AlertRepo* alert_repo = nullptr;
  store::HealthRepo* health_repo = nullptr;
  store::SystemEventRepo* system_event_repo = nullptr;
  alert::AlertDispatcher* alert_dispatcher = nullptr;
  evidence::EvidenceService* evidence_service = nullptr;
  baseline::BaselineService* baseline_service = nullptr;
  verify::VerificationService* verification_service = nullptr;
  AuthService* auth = nullptr;
  ConfigService* config = nullptr;
  PreviewHub* previews = nullptr;
  std::string media_child_executable;
  std::function<std::string(std::string_view)> env_lookup;
  std::function<std::int64_t()> now_utc_ms;
  std::function<std::int64_t()> mono_now_ms;
  std::int64_t started_mono_ms = 0;
  bool secure_cookies = false;  // set when served behind TLS termination
};

}  // namespace sentinel::api
