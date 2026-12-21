#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "geom/homography.hpp"
#include "geom/schedule.hpp"
#include "rules/rule_context.hpp"
#include "rules/rule_evaluator.hpp"
#include "rules/rule_types.hpp"

namespace sentinel::rules {

enum class RuleEventKind { confirmed, updated, closed };
std::string_view to_string(RuleEventKind kind) noexcept;

// Event lifecycle emitted by RuleEngine (persisted by the caller through
// EventRepo; the engine never touches the database). All state transitions use
// monotonic timestamps; persisted timestamps use the frame's wall-clock UTC.
struct RuleEvent {
  RuleEventKind kind = RuleEventKind::confirmed;
  std::string event_id;
  std::string camera_id;
  std::string rule_id;
  std::string rule_name;
  std::string rule_type;
  std::string zone_id;
  Severity severity = Severity::medium;
  double score = 0.0;
  std::string reason;
  nlohmann::json metrics = nlohmann::json::object();
  std::vector<std::uint64_t> track_ids;
  std::string rule_version;
  std::int64_t started_mono_ms = 0;
  std::int64_t started_utc_ms = 0;
  std::int64_t updated_utc_ms = 0;  // update time; closed_at for closed events
  std::uint64_t hits = 0;
};

struct RuleFrameInput {
  std::int64_t now_mono_ms = 0;
  std::int64_t now_utc_ms = 0;
  std::vector<sentinel::track::Track> tracks;
  std::vector<BaselineEvaluation> baselines;  // optional R8 input
};

struct RuleEngineOptions {
  std::string camera_id;
  double analysis_fps = 3.0;
  // Event id generator; defaults to core::new_event_id(). Tests / deterministic
  // simulations inject ULID-based deterministic factories.
  std::function<std::string()> event_id_factory;
  std::int64_t active_update_interval_ms = 1000;  // ACTIVE EventUpdate throttle (<= 1 Hz)
};

// Rule instance state machine + cooldown scopes + event lifecycle
// (Sections 6.8 / 8.6 / 8.7). One engine per camera; not thread-safe.
class RuleEngine {
 public:
  RuleEngine(RuleEngineOptions options, std::vector<RuleDefinition> rules,
             std::vector<ZoneRuleView> zones, std::vector<geom::Schedule> schedules,
             std::optional<geom::Homography> homography = std::nullopt);
  ~RuleEngine();

  RuleEngine(const RuleEngine&) = delete;
  RuleEngine& operator=(const RuleEngine&) = delete;

  // Evaluates every enabled rule for one analyzed frame and advances all
  // instances. Confirmed / throttled Updated / Closed events are returned in
  // deterministic order (rule order, then subject key order).
  std::vector<RuleEvent> process(const RuleFrameInput& input);

  // Emits Closed for every ACTIVE instance (clean shutdown, no cooldown) and
  // clears all state.
  std::vector<RuleEvent> shutdown(std::int64_t now_mono_ms, std::int64_t now_utc_ms);

  [[nodiscard]] std::size_t active_instance_count() const;
  [[nodiscard]] std::size_t instance_count() const;

 private:
  enum class InstanceState { idle, candidate, active, cooldown };

  struct Instance {
    std::string subject_key;
    std::string zone_id;
    InstanceState state = InstanceState::idle;
    std::vector<std::int64_t> hits;
    std::int64_t last_match_mono_ms = 0;
    std::int64_t active_since_mono_ms = 0;
    std::int64_t started_utc_ms = 0;
    std::int64_t cooldown_until_mono_ms = 0;
    std::int64_t last_update_emit_mono_ms = 0;
    std::string event_id;
    Severity severity = Severity::medium;
    double score = 0.0;
    std::string reason;
    nlohmann::json metrics = nlohmann::json::object();
    std::vector<std::uint64_t> track_ids;
    std::uint64_t observed_hits = 0;
    double confidence_sum = 0.0;
    std::uint64_t confidence_count = 0;
    bool escalated = false;
  };

  struct RuleRuntime {
    RuleDefinition definition;
    std::unique_ptr<RuleEvaluator> evaluator;
    const geom::Schedule* schedule = nullptr;  // null = always active
    std::map<std::string, Instance> instances;
  };

  std::map<std::string, RuleSignal> evaluate_signals(const RuleRuntime& runtime,
                                                     const RuleFrameInput& input) const;
  bool suppressed_by_scope(const RuleRuntime& runtime, const RuleSignal& signal,
                           std::int64_t now_mono_ms) const;
  void advance(RuleRuntime& runtime, Instance& instance, const RuleSignal* signal,
               const RuleFrameInput& input, std::vector<RuleEvent>& events);
  RuleEvent make_event(RuleEventKind kind, const RuleRuntime& runtime, const Instance& instance,
                       std::int64_t now_utc_ms) const;

  RuleEngineOptions options_;
  std::vector<ZoneRuleView> zones_;
  std::vector<geom::Schedule> schedules_;
  std::optional<geom::Homography> homography_;
  std::vector<RuleRuntime> rules_;
  std::map<std::string, std::int64_t> zone_cooldowns_;  // "rule_id|zone_id" -> until mono ms
  std::map<std::string, std::int64_t> rule_cooldowns_;  // rule_id -> until mono ms
};

}  // namespace sentinel::rules
