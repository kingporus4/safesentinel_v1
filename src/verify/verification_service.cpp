#include "verify/verification_service.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <fstream>
#include <iterator>
#include <utility>

#include <nlohmann/json.hpp>

#include "alert/alert_types.hpp"
#include "core/logging.hpp"
#include "core/metrics.hpp"
#include "core/time.hpp"
#include "store/event_repo.hpp"
#include "verify/http_verifier.hpp"

namespace sentinel::verify {
namespace {

using nlohmann::json;

constexpr std::int64_t kMinuteMs = 60'000;

std::string local_day_key(std::int64_t now_ms, std::string_view timezone) {
  if (const auto local = core::format_local_ms(now_ms, timezone)) {
    return local.value().substr(0, 10);
  }
  return core::format_utc_ms(now_ms).substr(0, 10);
}

void log_warn(core::Logger* logger, std::string_view message, const json& fields) {
  if (logger != nullptr) {
    logger->warn("verify", message, fields);
  }
}

void log_info(core::Logger* logger, std::string_view message, const json& fields) {
  if (logger != nullptr) {
    logger->info("verify", message, fields);
  }
}

}  // namespace

VerificationService::VerificationService(VerificationServiceOptions options)
    : options_(std::move(options)) {
  if (options_.verifier) {
    verifier_ = std::shared_ptr<IVerifier>(std::move(options_.verifier));
    injected_verifier_ = true;
  }
  recreate_verifier_locked();
}

VerificationService::~VerificationService() { stop(); }

std::int64_t VerificationService::now_utc_ms() const {
  return options_.now_utc_ms ? options_.now_utc_ms() : core::utc_now_ms();
}

void VerificationService::recreate_verifier_locked() {
  if (injected_verifier_) {
    available_ = verifier_ != nullptr;
    return;
  }
  if (options_.config.mode == VerificationMode::off || options_.config.endpoint_url.empty()) {
    verifier_.reset();
    available_ = false;
    return;
  }
  OpenAiVerifierOptions verifier_options;
  verifier_options.endpoint_url = options_.config.endpoint_url;
  verifier_options.api_key = options_.config.api_key;
  verifier_options.model = options_.config.model;
  verifier_options.prompt_template = options_.config.prompt_template;
  verifier_options.timeout_ms =
      std::max(100, static_cast<int>(std::llround(options_.config.timeout_seconds * 1000.0)));
  verifier_ = std::make_shared<OpenAiCompatibleVerifier>(std::move(verifier_options));
  available_ = true;
}

core::Status VerificationService::start() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (started_) {
    return core::Status::success();
  }
  stopping_ = false;
  try {
    thread_ = std::thread([this] { worker_loop(); });
  } catch (const std::exception& error) {
    return core::Status::error(
        core::ErrorCode::internal_error,
        std::string("cannot start verification worker: ") + error.what(), "verify");
  }
  started_ = true;
  if (options_.config.enabled() && !available_) {
    log_warn(options_.logger,
             "VLM verification endpoint is not configured; verification is skipped (fail-open)",
             {{"mode", std::string(to_string(options_.config.mode))}});
  }
  return core::Status::success();
}

void VerificationService::stop() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
  }
  cv_.notify_all();
  if (thread_.joinable()) {
    thread_.join();
  }
  std::deque<Job> remaining;
  VerificationConfig config;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    remaining.swap(queue_);
    config = options_.config;
    started_ = false;
  }
  for (const Job& job : remaining) {
    VerificationResult result;
    result.verdict = Verdict::unsure;
    result.reason = "verification service stopped";
    store_verification_result(job.event_id, "unverified", result, config, now_utc_ms());
    if (job.gated && options_.on_gated_ready) {
      options_.on_gated_ready(job.event_id);
    }
  }
}

void VerificationService::reconfigure(VerificationConfig config, std::string site_timezone) {
  std::lock_guard<std::mutex> lock(mutex_);
  options_.config = std::move(config);
  options_.site_timezone = std::move(site_timezone);
  camera_requests_.clear();
  day_key_.clear();
  day_count_ = 0;
  recreate_verifier_locked();
  if (options_.config.enabled() && !available_) {
    log_warn(options_.logger,
             "VLM verification endpoint is not configured; verification is skipped (fail-open)",
             {{"mode", std::string(to_string(options_.config.mode))}});
  }
}

VerificationConfig VerificationService::config() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return options_.config;
}

bool VerificationService::available() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return available_;
}

bool VerificationService::enabled_for(std::string_view severity) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return options_.config.enabled() && available_ &&
         alert::severity_at_least(std::string(severity), options_.config.min_severity);
}

std::string VerificationService::read_snapshot(std::string_view snapshot_path) const {
  if (snapshot_path.empty() || options_.data_dir.empty()) {
    return {};
  }
  const std::filesystem::path relative(snapshot_path);
  if (relative.is_absolute() || relative.has_root_name() || relative.has_root_directory()) {
    return {};
  }
  for (const auto& component : relative) {
    const std::string part = component.string();
    if (part == ".." || part == "." || part.empty()) {
      return {};
    }
  }
  std::ifstream stream(options_.data_dir / relative, std::ios::binary);
  if (!stream) {
    return {};
  }
  return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

void VerificationService::store_verification_result(const std::string& event_id,
                                                    const std::string& state,
                                                    const VerificationResult& result,
                                                    const VerificationConfig& config,
                                                    std::int64_t now_ms) {
  if (options_.event_repo == nullptr) {
    return;
  }
  const std::string now_text = core::format_utc_ms(now_ms);
  const json verification{
      {"state", state},
      {"verdict", std::string(to_string(result.verdict))},
      {"reason", result.reason},
      {"confidence", result.confidence},
      {"mode", std::string(to_string(config.mode))},
      {"model", config.model},
      {"checked_at_utc", now_text}};
  const core::Status stored =
      options_.event_repo->set_verification(event_id, verification.dump(), now_text);
  if (!stored) {
    log_warn(options_.logger, "cannot store verification result",
             {{"event_id", event_id}, {"detail", stored.error().describe()}});
  }
}

bool VerificationService::submit(std::string_view event_id, std::string_view camera_id,
                                 std::string_view rule_name, std::string_view severity,
                                 std::string_view snapshot_path) {
  std::lock_guard<std::mutex> lock(mutex_);
  const VerificationConfig& config = options_.config;
  if (!config.enabled() ||
      !alert::severity_at_least(std::string(severity), config.min_severity)) {
    return false;
  }
  const std::int64_t now_ms = now_utc_ms();
  if (!available_ || !verifier_) {
    VerificationResult result;
    result.verdict = Verdict::unsure;
    result.reason = "verification endpoint is not configured";
    store_verification_result(std::string(event_id), "unverified", result, config, now_ms);
    return false;
  }
  auto& times = camera_requests_[std::string(camera_id)];
  while (!times.empty() && times.front() <= now_ms - kMinuteMs) {
    times.pop_front();
  }
  std::string limited_reason;
  if (config.max_per_camera_per_minute > 0 &&
      static_cast<int>(times.size()) >= config.max_per_camera_per_minute) {
    limited_reason = "rate_limited_camera";
  }
  const std::string today = local_day_key(now_ms, options_.site_timezone);
  if (day_key_ != today) {
    day_key_ = today;
    day_count_ = 0;
  }
  if (limited_reason.empty() && config.max_per_day > 0 &&
      day_count_ >= config.max_per_day) {
    limited_reason = "rate_limited_day";
  }
  if (!limited_reason.empty()) {
    if (options_.metrics != nullptr) {
      options_.metrics->increment("verification_rate_limited_total", 1);
    }
    VerificationResult result;
    result.verdict = Verdict::unsure;
    result.reason = limited_reason;
    store_verification_result(std::string(event_id), "unverified", result, config, now_ms);
    log_info(options_.logger, "verification skipped by rate limit",
             {{"event_id", std::string(event_id)},
              {"camera_id", std::string(camera_id)},
              {"reason", limited_reason}});
    return false;
  }
  times.push_back(now_ms);
  ++day_count_;

  Job job;
  job.event_id = std::string(event_id);
  job.rule_name = std::string(rule_name);
  job.prompt = OpenAiCompatibleVerifier::render_prompt(config.prompt_template, rule_name);
  job.snapshot_jpeg = read_snapshot(snapshot_path);
  job.gated = config.mode == VerificationMode::gated;
  const bool gated = job.gated;
  queue_.push_back(std::move(job));
  if (options_.metrics != nullptr) {
    options_.metrics->increment("verification_requests_total", 1);
  }
  cv_.notify_all();
  return gated;
}

void VerificationService::worker_loop() {
  for (;;) {
    Job job;
    std::shared_ptr<IVerifier> verifier;
    VerificationConfig config;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
      if (stopping_) {
        break;
      }
      if (queue_.empty()) {
        continue;
      }
      job = std::move(queue_.front());
      queue_.pop_front();
      verifier = verifier_;
      config = options_.config;
    }

    VerificationResult result;
    result.verdict = Verdict::unsure;
    if (!verifier) {
      result.reason = "verifier is not available";
    } else {
      VerificationRequest request;
      request.event_id = job.event_id;
      request.rule_name = job.rule_name;
      request.snapshot_jpeg = job.snapshot_jpeg;
      request.prompt = job.prompt;
      try {
        if (auto* openai = dynamic_cast<OpenAiCompatibleVerifier*>(verifier.get())) {
          int timeout_ms =
              std::max(100, static_cast<int>(std::llround(config.timeout_seconds * 1000.0)));
          if (job.gated) {
            timeout_ms = std::min(timeout_ms, config.max_wait_ms);
          }
          result = openai->verify_with_timeout(request, timeout_ms);
        } else {
          result = verifier->verify(request);
        }
      } catch (const std::exception& error) {
        result.verdict = Verdict::unsure;
        result.reason = std::string("verification error: ") + error.what();
      }
    }
    const std::int64_t now_ms = now_utc_ms();
    const std::string state = result.verdict == Verdict::confirm
                                  ? "verified"
                                  : (result.verdict == Verdict::reject ? "rejected"
                                                                       : "unverified");
    store_verification_result(job.event_id, state, result, config, now_ms);
    if (options_.metrics != nullptr) {
      options_.metrics->increment(
          "verification_verdicts_total", core::MetricLabels{{"state", state}}, 1);
    }
    log_info(options_.logger, "verification completed",
             {{"event_id", job.event_id},
              {"state", state},
              {"verdict", std::string(to_string(result.verdict))},
              {"confidence", result.confidence},
              {"reason", result.reason}});
    if (job.gated && options_.on_gated_ready) {
      options_.on_gated_ready(job.event_id);
    }
  }
}

}  // namespace sentinel::verify
