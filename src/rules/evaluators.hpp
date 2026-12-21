#pragma once

#include <memory>

#include "rules/rule_context.hpp"
#include "rules/rule_evaluator.hpp"

namespace sentinel::rules {

// Creates the evaluator for `rule.type` (Section 8.6 R1-R8). The engine owns
// one evaluator instance per rule; evaluators with per-rule memories (R3
// StationaryMemory, R5 pair dwell, R6 crowding dwell) are stateful and must
// not be shared across cameras.
std::unique_ptr<RuleEvaluator> make_evaluator(const RuleDefinition& rule);

}  // namespace sentinel::rules
