#pragma once

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include "alert/alert_channel.hpp"
#include "alert/alert_config.hpp"
#include "alert/alert_types.hpp"
#include "core/result.hpp"
#include "store/alert_repo.hpp"
#include "store/event_repo.hpp"

namespace sentinel::core {
class Logger;
class MetricsRegistry;
}

namespace sentinel::store {
class SystemEventRepo;
}

namespace sentinel::alert {

struct AlertDispatcherOptions {
  std::string site_name;
  std::string site_timezone = "UTC";
  std::filesystem::path data_dir;
  AlertRuntimeConfig config;
  store::AlertRepo* alert_repo = nullptr;
  store::EventRepo* event_repo = nullptr;
  store::SystemEventRepo* system_event_repo = nullptr;
  core::MetricsRegistry* metrics = nullptr;
  core::Logger* logger = nullptr;
  // Empty = platform client (WinHTTP / libcurl).
  std::unique_ptr<IHttpClient> http_client;
  std::string telegram_api_base = "https://api.telegram.org";
  int poll_interval_ms = 250;
  std::size_t batch_size = 16;
  bool background = true;  // start() launches the dispatcher thread
  // Injectable clocks for deterministic tests (empty = system clocks).
  std::function<std::int64_t()> now_utc_ms;
  std::function<std::int64_t()> mono_ms;
};

struct AlertTestResult {
  bool ok = false;
  std::string status = "permanent";  // sent | retryable | permanent
  int http_status = 0;
  std::string error;
};

// Alert Dispatcher (Section 6.12): durable SQLite outbox with idempotent
// enqueue, severity filters, quiet hours, flood control, retries with
// backoff/Retry-After, Telegram and HMAC-signed webhook delivery.
class AlertDispatcher {
 public:
  explicit AlertDispatcher(AlertDispatcherOptions options);
  ~AlertDispatcher();

  AlertDispatcher(const AlertDispatcher&) = delete;
  AlertDispatcher& operator=(const AlertDispatcher&) = delete;

  core::Status start();
  void stop();

  // Outbox enqueue hooks (thread-safe; call after the event is persisted and
  // its snapshot has been recorded).
  void on_event_confirmed(std::string_view event_id);
  void on_event_closed(std::string_view event_id);
  void on_clip_ready(std::string_view event_id);

  // Processes one batch of due outbox rows; returns the number of delivery
  // attempts made. Exposed for deterministic tests.
  int dispatch_once();

  // Maintenance: deletes outbox rows older than 90 days (Section 7.5).
  void purge_old_rows();

  // Hot reload: atomically replaces channels, schedules, rule bindings and
  // site metadata. In-flight deliveries keep using their configuration
  // snapshot.
  void reconfigure(AlertRuntimeConfig config, std::string site_name,
                   std::string site_timezone);

  // Sends a one-off test notification through a channel without touching the
  // outbox (POST /api/alerts/test).
  AlertTestResult test_channel(std::string_view channel_id);

  [[nodiscard]] std::shared_ptr<const AlertRuntimeConfig> config() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace sentinel::alert
