#pragma once

#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace sentinel::rules {

// Evaluation input assembled by RuleEngine per analyzed frame (compiled rule,
// zone geometry, normalized track snapshots, compiled schedule state).
// Defined in Phase 3; the evaluator contract below is fixed in Phase 0.
struct RuleContext;

// Result of a pure per-type condition check (Section 6.8).
struct RuleSignal {
  bool matched = false;
  std::string subject_key;
  // Zone associated with the signal (used for zone-scoped cooldowns and the
  // events.zone_id column); empty when the rule is not zone-bound.
  std::string zone_id;
  nlohmann::json metrics = nlohmann::json::object();
  std::string reason;
};

// Polymorphic per rule type. Pure condition check only: persistence,
// cooldown and state live in RuleInstance, and evaluators never access the DB.
class RuleEvaluator {
 public:
  virtual ~RuleEvaluator() = default;
  RuleEvaluator(const RuleEvaluator&) = delete;
  RuleEvaluator& operator=(const RuleEvaluator&) = delete;

  [[nodiscard]] virtual std::string_view type() const noexcept = 0;
  [[nodiscard]] virtual RuleSignal evaluate(const RuleContext& context) const = 0;

 protected:
  RuleEvaluator() = default;
};

}  // namespace sentinel::rules
