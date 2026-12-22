#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include "core/result.hpp"
#include "verify/verification_config.hpp"
#include "verify/verifier.hpp"

namespace sentinel::core {
class Logger;
class MetricsRegistry;
}

namespace sentinel::store {
class EventRepo;
}

namespace sentinel::verify {

struct VerificationServiceOptions {
  std::filesystem::path data_dir;
  std::string site_timezone = "UTC";
  VerificationConfig config;
  store::EventRepo* event_repo = nullptr;
  core::MetricsRegistry* metrics = nullptr;
  core::Logger* logger = nullptr;
  // Optional injected verifier (tests); when null an OpenAiCompatibleVerifier
  // is built from `config` when a mode other than off and an endpoint exist.
  std::unique_ptr<IVerifier> verifier;
  std::function<std::int64_t()> now_utc_ms;
  // Gated mode: called after the verification result has been stored (or the
  // request timed out / failed) with event_id so the alert is enqueued.
  std::function<void(const std::string& event_id)> on_gated_ready;
};

// Optional VLM verification service (Section 6.10):
//  - modes off / async (alert sent immediately, result attached later) /
//    gated (alert held up to max_wait_ms, then sent as unverified on
//    timeout/error),
//  - per-camera/minute and global daily rate limits,
//  - fail-open: every failure returns verdict=unsure, increments metrics and
//    never blocks deterministic alerting,
//  - results stored in events.verification_json.
class VerificationService {
 public:
  explicit VerificationService(VerificationServiceOptions options);
  ~VerificationService();

  VerificationService(const VerificationService&) = delete;
  VerificationService& operator=(const VerificationService&) = delete;

  core::Status start();
  void stop();
  void reconfigure(VerificationConfig config, std::string site_timezone);

  [[nodiscard]] VerificationConfig config() const;
  [[nodiscard]] bool available() const;
  [[nodiscard]] bool enabled_for(std::string_view severity) const;

  // Submits a confirmed event for verification. Returns true when the service
  // has taken responsibility for the alert (gated mode): the caller must NOT
  // notify immediately and should rely on on_gated_ready. Returns false when
  // the caller must notify immediately (off/async/below severity/disabled/
  // rate-limited).
  bool submit(std::string_view event_id, std::string_view camera_id,
              std::string_view rule_name, std::string_view severity,
              std::string_view snapshot_path);

 private:
  struct Job {
    std::string event_id;
    std::string rule_name;
    std::string prompt;
    std::string snapshot_jpeg;
    bool gated = false;
  };

  void worker_loop();
  void recreate_verifier_locked();
  void store_verification_result(const std::string& event_id, const std::string& state,
                                 const VerificationResult& result,
                                 const VerificationConfig& config, std::int64_t now_ms);
  std::string read_snapshot(std::string_view snapshot_path) const;
  std::int64_t now_utc_ms() const;

  VerificationServiceOptions options_;
  mutable std::mutex mutex_;
  std::shared_ptr<IVerifier> verifier_;
  bool injected_verifier_ = false;
  bool available_ = false;
  std::deque<Job> queue_;
  std::condition_variable cv_;
  std::thread thread_;
  bool started_ = false;
  bool stopping_ = false;
  std::map<std::string, std::deque<std::int64_t>> camera_requests_;
  std::string day_key_;
  int day_count_ = 0;
};

}  // namespace sentinel::verify
