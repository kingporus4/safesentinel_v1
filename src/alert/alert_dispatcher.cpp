#include "alert/alert_dispatcher.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "alert/alert_payload.hpp"
#include "alert/http_client.hpp"
#include "core/logging.hpp"
#include "core/metrics.hpp"
#include "core/redact.hpp"
#include "core/time.hpp"
#include "store/system_event_repo.hpp"

namespace sentinel::alert {
namespace {

using core::Error;
using core::ErrorCode;
using core::Status;
using nlohmann::json;

constexpr std::int64_t kHourMs = 3'600'000;
constexpr std::int64_t kOutboxRetentionMs = 90LL * 86'400'000LL;
constexpr std::int64_t kTelegramMinIntervalMs = 1000;

std::string strip_url_secrets(std::string_view url) {
  // Keep scheme://host/path for diagnostics; drop query and fragment.
  const auto cut = url.find_first_of("?#");
  std::string result(url.substr(0, cut));
  return result;
}

std::string summarize_event(const store::EventRecord& event, AlertPurpose purpose) {
  std::string summary = event.severity + " " + event.rule_type + " '" + event.rule_name +
                        "' camera=" + event.camera_id;
  if (purpose != AlertPurpose::alert) {
    summary += " [" + std::string(to_string(purpose)) + "]";
  }
  return summary;
}

}  // namespace

struct AlertDispatcher::Impl {
  explicit Impl(AlertDispatcherOptions opts) : options(std::move(opts)) {
    if (!options.http_client) {
      options.http_client = create_http_client();
    }
    if (!options.now_utc_ms) {
      options.now_utc_ms = [] { return core::utc_now_ms(); };
    }
    if (!options.mono_ms) {
      options.mono_ms = [] { return core::mono_now_ms(); };
    }
    options.poll_interval_ms = std::max(10, options.poll_interval_ms);
    options.batch_size = std::max<std::size_t>(1, options.batch_size);
    active_config = std::make_shared<AlertRuntimeConfig>(std::move(options.config));
    site_name = options.site_name;
    site_timezone = options.site_timezone;
  }

  AlertDispatcherOptions options;
  mutable std::mutex config_mutex;
  std::shared_ptr<const AlertRuntimeConfig> active_config;
  std::string site_name;
  std::string site_timezone;
  std::mutex mutex;
  std::condition_variable cv;
  bool stopping = false;
  bool started = false;
  bool wake_pending = false;
  std::thread thread;
  std::atomic<std::int64_t> telegram_next_mono_ms{0};

  std::shared_ptr<const AlertRuntimeConfig> current_config() const {
    std::lock_guard<std::mutex> lock(config_mutex);
    return active_config;
  }

  std::pair<std::string, std::string> current_site() const {
    std::lock_guard<std::mutex> lock(config_mutex);
    return {site_name, site_timezone};
  }

  void reconfigure(AlertRuntimeConfig config, std::string new_site_name,
                   std::string new_site_timezone) {
    auto updated = std::make_shared<AlertRuntimeConfig>(std::move(config));
    const std::size_t channel_count = updated->channels.size();
    {
      std::lock_guard<std::mutex> lock(config_mutex);
      active_config = std::move(updated);
      site_name = std::move(new_site_name);
      site_timezone = std::move(new_site_timezone);
    }
    log_info("alert configuration reloaded", {{"channels", channel_count}});
  }

  std::int64_t now_utc() const { return options.now_utc_ms(); }
  std::int64_t now_mono() const { return options.mono_ms(); }

  void log_info(std::string_view message, const json& fields = json::object()) const {
    if (options.logger != nullptr) {
      options.logger->info("alert", message, fields);
    }
  }
  void log_warn(std::string_view message, const json& fields = json::object()) const {
    if (options.logger != nullptr) {
      options.logger->warn("alert", message, fields);
    }
  }
  void log_error(std::string_view message, const json& fields = json::object()) const {
    if (options.logger != nullptr) {
      options.logger->error("alert", message, fields);
    }
  }

  void record_system_event(std::string_view level, std::string_view code,
                           std::string_view message, const json& detail = json::object()) {
    if (options.system_event_repo == nullptr) {
      return;
    }
    store::SystemEventRecord record;
    record.ts_utc = core::format_utc_ms(now_utc());
    record.level = std::string(level);
    record.component = "alert";
    record.code = std::string(code);
    record.message = std::string(message);
    if (!detail.empty()) {
      record.detail_json = detail.dump();
    }
    const Status inserted = options.system_event_repo->insert(record);
    if (!inserted) {
      log_warn("cannot record system event", {{"code", std::string(code)}});
    }
  }

  ChannelSendContext make_context(const AlertChannelConfig& channel) const {
    ChannelSendContext context;
    context.channel = channel;
    context.data_dir = options.data_dir;
    const auto site = current_site();
    context.site_name = site.first;
    context.site_timezone = site.second;
    context.telegram_api_base = options.telegram_api_base;
    context.http = options.http_client.get();
    return context;
  }

  void wake() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      wake_pending = true;
    }
    cv.notify_one();
  }

  core::Result<int> enqueue(std::string_view event_id, AlertPurpose purpose) {
    if (options.alert_repo == nullptr || options.event_repo == nullptr) {
      return Error{ErrorCode::invalid_argument, "alert repositories are not configured",
                   "alert_dispatcher"};
    }
    const auto fetched = options.event_repo->get(event_id);
    if (!fetched) {
      return fetched.error();
    }
    if (!fetched.value().has_value()) {
      return Error{ErrorCode::not_found, "event '" + std::string(event_id) + "' not found",
                   "alert_dispatcher"};
    }
    const store::EventRecord& event = fetched.value().value();
    const auto config = current_config();
    const RuleNotifyBinding* binding =
        config->find_binding(event.camera_id, event.rule_id);
    if (binding == nullptr || binding->channel_ids.empty()) {
      return 0;
    }

    const std::int64_t now_ms = now_utc();
    const std::string now_utc_text = core::format_utc_ms(now_ms);
    std::optional<std::int64_t> started_ms;
    if (const auto parsed = core::parse_utc_ms(event.started_at_utc); parsed) {
      started_ms = parsed.value();
    }

    int inserted_count = 0;
    for (const std::string& channel_id : binding->channel_ids) {
      const AlertChannelConfig* channel = config->find_channel(channel_id);
      if (channel == nullptr) {
        continue;
      }
      if (!severity_at_least(event.severity, channel->min_severity)) {
        continue;
      }
      if (purpose == AlertPurpose::clip_ready && !channel->send_clip_followup) {
        continue;
      }
      if (purpose == AlertPurpose::event_closed && !channel->notify_on_close) {
        continue;
      }

      store::AlertRecord record;
      record.event_id = event.id;
      record.channel_id = channel->id;
      record.purpose = std::string(to_string(purpose));
      record.idempotency_key = build_idempotency_key(event.id, channel->id, purpose);
      record.max_attempts = std::clamp(channel->max_attempts, 1, 20);
      record.created_at_utc = now_utc_text;
      record.updated_at_utc = now_utc_text;
      record.payload_summary = summarize_event(event, purpose);
      if (channel->type == ChannelType::telegram) {
        record.destination = channel->chat_id;
      } else {
        record.destination = strip_url_secrets(channel->url);
      }

      // Policy: quiet hours (non-critical only) and flood control (alerts
      // only, Section 6.12). Suppressed notifications are stored as rows.
      std::string suppressed_reason;
      if (!channel->quiet_hours_schedule.empty() && event.severity != "critical" &&
          started_ms.has_value()) {
        const auto schedule_it = config->schedules.find(channel->quiet_hours_schedule);
        if (schedule_it != config->schedules.end() &&
            schedule_it->second.active_at(*started_ms)) {
          suppressed_reason = "quiet_hours";
        }
      }
      if (suppressed_reason.empty() && purpose == AlertPurpose::alert &&
          binding->max_alerts_per_hour > 0) {
        const std::string since_utc = core::format_utc_ms(now_ms - kHourMs);
        const auto count = options.alert_repo->count_notifications_for_rule_since(
            event.camera_id, event.rule_id, since_utc);
        if (count && count.value() >= binding->max_alerts_per_hour) {
          suppressed_reason = "flood_control";
        }
      }
      if (!suppressed_reason.empty()) {
        record.status = "suppressed";
        record.last_error = suppressed_reason;
      } else {
        record.status = "pending";
        record.next_attempt_at_utc = now_utc_text;
      }

      const auto enqueued = options.alert_repo->enqueue(record);
      if (!enqueued) {
        log_warn("cannot enqueue alert",
                 {{"event_id", event.id},
                  {"channel_id", channel->id},
                  {"purpose", record.purpose},
                  {"detail", enqueued.error().describe()}});
        continue;
      }
      if (!enqueued.value().inserted) {
        continue;  // idempotent duplicate
      }
      ++inserted_count;
      if (!suppressed_reason.empty()) {
        if (suppressed_reason == "flood_control" && options.metrics != nullptr) {
          options.metrics->increment("alerts_suppressed_flood", 1);
        }
        log_info("alert suppressed",
                 {{"event_id", event.id},
                  {"channel_id", channel->id},
                  {"purpose", record.purpose},
                  {"reason", suppressed_reason}});
      } else {
        log_info("alert enqueued",
                 {{"event_id", event.id},
                  {"channel_id", channel->id},
                  {"purpose", record.purpose},
                  {"alert_id", enqueued.value().id}});
      }
    }
    if (inserted_count > 0) {
      wake();
    }
    return inserted_count;
  }

  void handle_outcome(const store::AlertRecord& alert, const store::EventRecord& event,
                      const AlertChannelConfig& channel, const AlertSendOutcome& outcome) {
    const std::int64_t now_ms = now_utc();
    const std::string now_utc_text = core::format_utc_ms(now_ms);
    const int attempts = alert.attempts + 1;
    const core::MetricLabels labels{{"channel_id", channel.id}};
    const auto http_status = [&outcome]() -> std::optional<int> {
      return outcome.http_status > 0 ? std::optional<int>(outcome.http_status) : std::nullopt;
    }();

    if (outcome.kind == AlertSendOutcome::Kind::sent) {
      const Status updated = options.alert_repo->record_attempt(
          alert.id, "sent", attempts, std::nullopt, std::nullopt, http_status, now_utc_text,
          now_utc_text);
      if (!updated) {
        log_warn("cannot record alert delivery",
                 {{"alert_id", alert.id}, {"detail", updated.error().describe()}});
      }
      if (options.metrics != nullptr) {
        options.metrics->increment("alerts_sent_total", labels, 1);
        options.metrics->set_gauge("alerts_last_success_utc_ms", labels,
                                   static_cast<double>(now_ms));
      }
      if (alert.purpose == "alert") {
        const Status notified =
            options.event_repo->set_notified(alert.event_id, true, now_utc_text);
        if (!notified) {
          log_warn("cannot mark event notified",
                   {{"event_id", alert.event_id}, {"detail", notified.error().describe()}});
        }
      }
      log_info("alert delivered",
               {{"event_id", alert.event_id},
                {"channel_id", channel.id},
                {"purpose", alert.purpose},
                {"attempts", attempts},
                {"http_status", outcome.http_status}});
      return;
    }

    const std::string error =
        outcome.error.empty() ? std::string("delivery failed") : outcome.error;
    if (outcome.kind == AlertSendOutcome::Kind::retryable && attempts < alert.max_attempts) {
      std::int64_t delay_seconds =
          outcome.retry_after_seconds.value_or(retry_backoff_seconds(attempts));
      delay_seconds = std::clamp<std::int64_t>(delay_seconds, 1, 86'400);
      const std::string next_attempt = core::format_utc_ms(now_ms + delay_seconds * 1000);
      const Status updated = options.alert_repo->record_attempt(
          alert.id, "failed_retryable", attempts, next_attempt, error, http_status,
          now_utc_text, std::nullopt);
      if (!updated) {
        log_warn("cannot record alert retry",
                 {{"alert_id", alert.id}, {"detail", updated.error().describe()}});
      }
      if (options.metrics != nullptr) {
        options.metrics->increment("alerts_failed_total", labels, 1);
      }
      log_warn("alert delivery failed; retry scheduled",
               {{"event_id", alert.event_id},
                {"channel_id", channel.id},
                {"purpose", alert.purpose},
                {"attempts", attempts},
                {"max_attempts", alert.max_attempts},
                {"retry_in_seconds", delay_seconds},
                {"error", error}});
      return;
    }

    const Status updated = options.alert_repo->record_attempt(
        alert.id, "failed_permanent", attempts, std::nullopt, error, http_status, now_utc_text,
        std::nullopt);
    if (!updated) {
      log_warn("cannot record alert failure",
               {{"alert_id", alert.id}, {"detail", updated.error().describe()}});
    }
    if (options.metrics != nullptr) {
      options.metrics->increment("alerts_failed_total", labels, 1);
    }
    log_error("alert delivery failed permanently",
              {{"event_id", alert.event_id},
               {"channel_id", channel.id},
               {"purpose", alert.purpose},
               {"attempts", attempts},
               {"error", error}});
    record_system_event("error", "alert_failed_permanent",
                        "Alert delivery failed permanently",
                        {{"event_id", alert.event_id},
                         {"channel_id", channel.id},
                         {"purpose", alert.purpose},
                         {"error", error}});
    (void)event;
  }

  int dispatch_once() {
    if (options.alert_repo == nullptr || options.event_repo == nullptr) {
      return 0;
    }
    const std::int64_t now_ms = now_utc();
    const std::string now_utc_text = core::format_utc_ms(now_ms);
    const auto due = options.alert_repo->list_due(now_utc_text, options.batch_size);
    if (!due) {
      log_warn("cannot poll alert outbox", {{"detail", due.error().describe()}});
      return 0;
    }
    int attempted = 0;
    const auto config = current_config();
    for (const store::AlertRecord& alert : due.value()) {
      const AlertChannelConfig* channel = config->find_channel(alert.channel_id);
      if (channel == nullptr) {
        const Status updated = options.alert_repo->record_attempt(
            alert.id, "failed_permanent", alert.attempts + 1, std::nullopt,
            "alert channel '" + alert.channel_id + "' is not configured", std::nullopt,
            now_utc_text, std::nullopt);
        static_cast<void>(updated);
        if (options.metrics != nullptr) {
          options.metrics->increment("alerts_failed_total", {{"channel_id", alert.channel_id}},
                                     1);
        }
        continue;
      }
      if (channel->type == ChannelType::telegram &&
          now_mono() < telegram_next_mono_ms.load(std::memory_order_relaxed)) {
        continue;  // global Telegram 1 msg/s rate limit; stays pending
      }
      const auto fetched = options.event_repo->get(alert.event_id);
      if (!fetched || !fetched.value().has_value()) {
        const Status updated = options.alert_repo->record_attempt(
            alert.id, "failed_permanent", alert.attempts + 1, std::nullopt,
            "event '" + alert.event_id + "' not found", std::nullopt, now_utc_text,
            std::nullopt);
        static_cast<void>(updated);
        continue;
      }
      const store::EventRecord& event = fetched.value().value();
      const AlertSendOutcome outcome =
          send_alert(make_context(*channel), alert, event);
      ++attempted;
      if (channel->type == ChannelType::telegram) {
        telegram_next_mono_ms.store(now_mono() + kTelegramMinIntervalMs,
                                    std::memory_order_relaxed);
      }
      handle_outcome(alert, event, *channel, outcome);
    }
    if (options.metrics != nullptr) {
      const auto pending = options.alert_repo->count_pending();
      if (pending) {
        options.metrics->set_gauge("alerts_outbox_pending",
                                   static_cast<double>(pending.value()));
      }
    }
    return attempted;
  }

  void loop() {
    for (;;) {
      {
        std::unique_lock<std::mutex> lock(mutex);
        if (stopping) {
          break;
        }
        if (!wake_pending) {
          cv.wait_for(lock, std::chrono::milliseconds(options.poll_interval_ms),
                      [this] { return stopping || wake_pending; });
        }
        wake_pending = false;
        if (stopping) {
          break;
        }
      }
      try {
        dispatch_once();
      } catch (const std::exception& error) {
        log_error("alert dispatcher error", {{"detail", error.what()}});
      } catch (...) {
        log_error("alert dispatcher error", {{"detail", "unknown exception"}});
      }
    }
  }
};

AlertDispatcher::AlertDispatcher(AlertDispatcherOptions options)
    : impl_(std::make_unique<Impl>(std::move(options))) {}

AlertDispatcher::~AlertDispatcher() { stop(); }

core::Status AlertDispatcher::start() {
  Impl& s = *impl_;
  if (s.options.alert_repo == nullptr || s.options.event_repo == nullptr) {
    return Status::error(ErrorCode::invalid_argument,
                         "alert dispatcher requires alert_repo and event_repo", "alert_dispatcher");
  }
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.started) {
      return Status::success();
    }
    s.stopping = false;
    s.wake_pending = false;
    s.started = true;
  }
  if (s.options.background) {
    s.thread = std::thread([&s] { s.loop(); });
  }
  s.log_info("alert dispatcher started",
             {{"channels", s.options.config.channels.size()},
              {"bindings", s.options.config.bindings.size()}});
  return Status::success();
}

void AlertDispatcher::stop() {
  Impl& s = *impl_;
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.started) {
      return;
    }
    s.stopping = true;
    s.started = false;
  }
  s.cv.notify_all();
  if (s.thread.joinable()) {
    s.thread.join();
  }
  s.log_info("alert dispatcher stopped");
}

void AlertDispatcher::on_event_confirmed(std::string_view event_id) {
  const auto result = impl_->enqueue(event_id, AlertPurpose::alert);
  if (!result) {
    impl_->log_warn("cannot enqueue confirmed-event alerts",
                    {{"event_id", std::string(event_id)},
                     {"detail", result.error().describe()}});
  }
}

void AlertDispatcher::on_event_closed(std::string_view event_id) {
  const auto result = impl_->enqueue(event_id, AlertPurpose::event_closed);
  if (!result) {
    impl_->log_warn("cannot enqueue event-closed alerts",
                    {{"event_id", std::string(event_id)},
                     {"detail", result.error().describe()}});
  }
}

void AlertDispatcher::on_clip_ready(std::string_view event_id) {
  const auto result = impl_->enqueue(event_id, AlertPurpose::clip_ready);
  if (!result) {
    impl_->log_warn("cannot enqueue clip-ready alerts",
                    {{"event_id", std::string(event_id)},
                     {"detail", result.error().describe()}});
  }
}

int AlertDispatcher::dispatch_once() { return impl_->dispatch_once(); }

void AlertDispatcher::purge_old_rows() {
  Impl& s = *impl_;
  if (s.options.alert_repo == nullptr) {
    return;
  }
  const std::int64_t cutoff_ms = s.now_utc() - kOutboxRetentionMs;
  const auto purged =
      s.options.alert_repo->purge_older_than(core::format_utc_ms(cutoff_ms));
  if (purged && purged.value() > 0) {
    s.log_info("purged old alert outbox rows", {{"count", purged.value()}});
  }
}

void AlertDispatcher::reconfigure(AlertRuntimeConfig config, std::string site_name,
                                  std::string site_timezone) {
  impl_->reconfigure(std::move(config), std::move(site_name), std::move(site_timezone));
}

AlertTestResult AlertDispatcher::test_channel(std::string_view channel_id) {
  AlertTestResult result;
  if (channel_id.empty()) {
    result.error = "channel_id is required";
    return result;
  }
  const auto config = impl_->current_config();
  const AlertChannelConfig* channel = config->find_channel(channel_id);
  if (channel == nullptr) {
    result.status = "permanent";
    result.error = "alert channel '" + std::string(channel_id) + "' is not configured";
    return result;
  }
  const std::int64_t now_ms = impl_->now_utc();
  store::EventRecord event;
  event.id = "test-" + core::format_utc_ms(now_ms);
  event.camera_id = "test";
  event.rule_id = "test";
  event.rule_name = "Safe Sentinel test alert";
  event.rule_type = "test";
  event.severity = "low";
  event.reason = "This is a test notification from Safe Sentinel.";
  event.started_at_utc = core::format_utc_ms(now_ms);
  const auto site = impl_->current_site();
  if (const auto local = core::format_local_ms(now_ms, site.second); local) {
    event.started_at_local = local.value();
  }
  event.event_state = "closed";
  event.created_at_utc = event.started_at_utc;
  event.updated_at_utc = event.started_at_utc;
  store::AlertRecord alert;
  alert.event_id = event.id;
  alert.channel_id = channel->id;
  alert.purpose = "alert";
  alert.idempotency_key = build_idempotency_key(event.id, channel->id, AlertPurpose::alert);
  const AlertSendOutcome outcome = send_alert(impl_->make_context(*channel), alert, event);
  result.http_status = outcome.http_status;
  result.error = outcome.error;
  switch (outcome.kind) {
    case AlertSendOutcome::Kind::sent:
      result.ok = true;
      result.status = "sent";
      break;
    case AlertSendOutcome::Kind::retryable:
      result.status = "retryable";
      break;
    case AlertSendOutcome::Kind::permanent:
      result.status = "permanent";
      break;
  }
  impl_->log_info("test alert sent",
                  {{"channel_id", channel->id}, {"status", result.status}, {"ok", result.ok}});
  return result;
}

std::shared_ptr<const AlertRuntimeConfig> AlertDispatcher::config() const {
  return impl_->current_config();
}

}  // namespace sentinel::alert
