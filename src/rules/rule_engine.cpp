#include "rules/rule_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <utility>

#include "core/id.hpp"
#include "rules/evaluators.hpp"
#include "rules/scoring.hpp"

namespace sentinel::rules {
namespace {

using sentinel::track::Track;
using sentinel::track::TrackState;

std::int64_t seconds_to_ms(double seconds) {
  return static_cast<std::int64_t>(std::llround(seconds * 1000.0));
}

std::vector<std::uint64_t> extract_track_ids(const RuleSignal& signal) {
  std::vector<std::uint64_t> ids;
  const auto collect = [&ids, &signal](const char* key) {
    const auto it = signal.metrics.find(key);
    if (it == signal.metrics.end() || !it->is_array()) {
      return false;
    }
    for (const auto& item : *it) {
      if (item.is_number_integer()) {
        const std::int64_t value = item.get<std::int64_t>();
        if (value > 0) {
          ids.push_back(static_cast<std::uint64_t>(value));
        }
      }
    }
    return !ids.empty();
  };
  if (!collect("pair_track_ids") && !collect("track_ids")) {
    if (signal.subject_key.rfind("track:", 0) == 0) {
      try {
        const unsigned long long value =
            std::stoull(signal.subject_key.substr(6));
        ids.push_back(static_cast<std::uint64_t>(value));
      } catch (const std::exception&) {
        // Not a numeric track key.
      }
    }
  }
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  return ids;
}

double distance_squared(const Track& first, const Track& second) {
  const double dx = static_cast<double>(first.anchor_x) - static_cast<double>(second.anchor_x);
  const double dy = static_cast<double>(first.anchor_y) - static_cast<double>(second.anchor_y);
  return dx * dx + dy * dy;
}

std::optional<double> best_baseline_score(const std::vector<BaselineEvaluation>& baselines,
                                          const std::string& zone_id,
                                          const std::string& class_name,
                                          const std::vector<std::string>& target_classes) {
  if (zone_id.empty()) {
    return std::nullopt;
  }
  bool found = false;
  double best = 0.0;
  for (const BaselineEvaluation& baseline : baselines) {
    if (baseline.zone_id != zone_id) {
      continue;
    }
    if (!class_name.empty()) {
      if (!baseline.class_name.empty() && baseline.class_name != class_name) {
        continue;
      }
    } else if (!target_classes.empty() && !baseline.class_name.empty() &&
               !class_in_set(baseline.class_name, target_classes)) {
      continue;
    }
    if (!found || baseline.s_b > best) {
      best = baseline.s_b;
      found = true;
    }
  }
  if (!found) {
    return std::nullopt;
  }
  return best;
}

}  // namespace

std::string_view to_string(RuleEventKind kind) noexcept {
  switch (kind) {
    case RuleEventKind::confirmed:
      return "confirmed";
    case RuleEventKind::updated:
      return "updated";
    case RuleEventKind::closed:
      return "closed";
  }
  return "confirmed";
}

RuleEngine::RuleEngine(RuleEngineOptions options, std::vector<RuleDefinition> rules,
                       std::vector<ZoneRuleView> zones, std::vector<geom::Schedule> schedules,
                       std::optional<geom::Homography> homography)
    : options_(std::move(options)),
      zones_(std::move(zones)),
      schedules_(std::move(schedules)),
      homography_(std::move(homography)) {
  if (!options_.event_id_factory) {
    options_.event_id_factory = [] { return core::new_event_id(); };
  }
  if (options_.active_update_interval_ms <= 0) {
    options_.active_update_interval_ms = 1000;
  }
  rules_.reserve(rules.size());
  for (RuleDefinition& definition : rules) {
    RuleRuntime runtime;
    if (definition.schedule != "always") {
      const geom::Schedule* schedule = nullptr;
      for (const geom::Schedule& candidate : schedules_) {
        if (candidate.spec().id == definition.schedule) {
          schedule = &candidate;
          break;
        }
      }
      if (schedule == nullptr) {
        throw std::invalid_argument("rule '" + definition.id +
                                    "' references unknown schedule '" + definition.schedule + "'");
      }
      runtime.schedule = schedule;
    }
    runtime.evaluator = make_evaluator(definition);
    runtime.definition = std::move(definition);
    rules_.push_back(std::move(runtime));
  }
}

RuleEngine::~RuleEngine() = default;

std::map<std::string, RuleSignal> RuleEngine::evaluate_signals(
    const RuleRuntime& runtime, const RuleFrameInput& input) const {
  std::map<std::string, RuleSignal> signals;
  const RuleDefinition& definition = runtime.definition;
  const std::vector<Track>& tracks = input.tracks;
  RuleContext base;
  base.camera_id = options_.camera_id;
  base.now_mono_ms = input.now_mono_ms;
  base.now_utc_ms = input.now_utc_ms;
  base.tracks = &tracks;
  base.rule = &definition;
  base.zones = &zones_;
  base.homography = homography_.has_value() ? &*homography_ : nullptr;
  base.analysis_fps = options_.analysis_fps;

  const auto attach_baseline_score = [&](RuleSignal& signal, const std::string& class_name) {
    if (!definition.use_baseline || definition.type == RuleType::baseline_anomaly) {
      return;
    }
    const std::optional<double> score = best_baseline_score(
        input.baselines, signal.zone_id, class_name, definition.target_classes);
    if (score.has_value()) {
      signal.metrics["baseline_score"] = *score;
    }
  };
  const auto evaluate_track = [&](std::size_t index) {
    RuleContext context = base;
    context.primary_track = index;
    RuleSignal signal = runtime.evaluator->evaluate(context);
    if (signal.matched) {
      if (signal.subject_key.empty()) {
        signal.subject_key = "track:" + std::to_string(tracks[index].id);
      }
      attach_baseline_score(signal, tracks[index].class_name);
      signals.emplace(signal.subject_key, std::move(signal));
    }
  };

  switch (definition.type) {
    case RuleType::zone_presence:
    case RuleType::loitering:
    case RuleType::stationary:
    case RuleType::wrong_direction:
    case RuleType::line_crossing:
      for (std::size_t i = 0; i < tracks.size(); ++i) {
        const Track& track = tracks[i];
        if (track.state != TrackState::confirmed) {
          continue;
        }
        if (!class_in_set(track.class_name, definition.target_classes)) {
          continue;
        }
        evaluate_track(i);
      }
      break;
    case RuleType::proximity: {
      const std::vector<std::string>& classes_a =
          definition.params.class_a.empty() ? definition.target_classes
                                            : definition.params.class_a;
      if (definition.params.class_b.empty()) {
        break;
      }
      std::vector<std::size_t> indices_a;
      std::vector<std::size_t> indices_b;
      for (std::size_t i = 0; i < tracks.size(); ++i) {
        const Track& track = tracks[i];
        const bool usable =
            track.state == TrackState::confirmed ||
            (track.state == TrackState::lost &&
             input.now_mono_ms - track.last_seen_mono_ms <= definition.params.ignore_lost_ms);
        if (!usable) {
          continue;
        }
        if (class_in_set(track.class_name, classes_a)) {
          indices_a.push_back(i);
        }
        if (class_in_set(track.class_name, definition.params.class_b)) {
          indices_b.push_back(i);
        }
      }
      const bool capped = indices_a.size() * indices_b.size() > 4096;
      for (const std::size_t index_a : indices_a) {
        std::vector<std::size_t> candidates = indices_b;
        if (capped) {
          std::sort(candidates.begin(), candidates.end(),
                    [&tracks, index_a](std::size_t lhs, std::size_t rhs) {
                      return distance_squared(tracks[index_a], tracks[lhs]) <
                                     distance_squared(tracks[index_a], tracks[rhs])
                                 ? true
                                 : (distance_squared(tracks[index_a], tracks[lhs]) ==
                                            distance_squared(tracks[index_a], tracks[rhs]) &&
                                    lhs < rhs);
                    });
          if (candidates.size() > 64U) {
            candidates.resize(64U);
          }
        }
        for (const std::size_t index_b : candidates) {
          if (index_a == index_b) {
            continue;
          }
          RuleContext context = base;
          context.primary_track = index_a;
          context.secondary_track = index_b;
          RuleSignal signal = runtime.evaluator->evaluate(context);
          if (signal.matched) {
            attach_baseline_score(signal, tracks[index_a].class_name);
            signals.emplace(signal.subject_key, std::move(signal));
          }
        }
      }
      break;
    }
    case RuleType::crowding:
      for (const std::string& zone_id : definition.zones) {
        RuleContext context = base;
        context.zone_id = zone_id;
        RuleSignal signal = runtime.evaluator->evaluate(context);
        if (signal.matched) {
          attach_baseline_score(signal, {});
          signals.emplace(signal.subject_key, std::move(signal));
        }
      }
      break;
    case RuleType::baseline_anomaly:
      for (const std::string& zone_id : definition.zones) {
        for (const BaselineEvaluation& baseline : input.baselines) {
          if (!baseline.at_boundary) {
            continue;  // R8 persistence is evaluated per bucket boundary
          }
          if (baseline.zone_id != zone_id) {
            continue;
          }
          if (!definition.target_classes.empty() && !baseline.class_name.empty() &&
              !class_in_set(baseline.class_name, definition.target_classes)) {
            continue;
          }
          if (definition.params.metric != "any" &&
              definition.params.metric != baseline.metric) {
            continue;
          }
          RuleContext context = base;
          context.zone_id = zone_id;
          context.baseline = &baseline;
          RuleSignal signal = runtime.evaluator->evaluate(context);
          if (signal.matched) {
            signals.emplace(signal.subject_key, std::move(signal));
          }
        }
      }
      break;
  }
  return signals;
}

bool RuleEngine::suppressed_by_scope(const RuleRuntime& runtime, const RuleSignal& signal,
                                     std::int64_t now_mono_ms) const {
  const RuleDefinition& definition = runtime.definition;
  switch (definition.cooldown.scope) {
    case CooldownScope::subject:
      return false;
    case CooldownScope::zone: {
      const auto cooldown =
          zone_cooldowns_.find(definition.id + "|" + signal.zone_id);
      if (cooldown != zone_cooldowns_.end() && now_mono_ms < cooldown->second) {
        return true;
      }
      for (const auto& [key, instance] : runtime.instances) {
        (void)key;
        if (instance.state == InstanceState::active && instance.zone_id == signal.zone_id) {
          return true;
        }
      }
      return false;
    }
    case CooldownScope::rule: {
      const auto cooldown = rule_cooldowns_.find(definition.id);
      if (cooldown != rule_cooldowns_.end() && now_mono_ms < cooldown->second) {
        return true;
      }
      for (const auto& [key, instance] : runtime.instances) {
        (void)key;
        if (instance.state == InstanceState::active) {
          return true;
        }
      }
      return false;
    }
  }
  return false;
}

RuleEvent RuleEngine::make_event(RuleEventKind kind, const RuleRuntime& runtime,
                                 const Instance& instance, std::int64_t now_utc_ms) const {
  RuleEvent event;
  event.kind = kind;
  event.event_id = instance.event_id;
  event.camera_id = options_.camera_id;
  event.rule_id = runtime.definition.id;
  event.rule_name = runtime.definition.name;
  event.rule_type = std::string(to_string(runtime.definition.type));
  event.zone_id = instance.zone_id;
  event.severity = instance.severity;
  event.score = instance.score;
  event.reason = instance.reason;
  event.metrics = instance.metrics;
  event.track_ids = instance.track_ids;
  event.rule_version = runtime.definition.rule_version;
  event.started_mono_ms = instance.active_since_mono_ms;
  event.started_utc_ms = instance.started_utc_ms;
  event.updated_utc_ms = now_utc_ms;
  event.hits = instance.observed_hits;
  return event;
}

void RuleEngine::advance(RuleRuntime& runtime, Instance& instance, const RuleSignal* signal,
                         const RuleFrameInput& input, std::vector<RuleEvent>& events) {
  const RuleDefinition& definition = runtime.definition;
  const bool matched = signal != nullptr && signal->matched;
  const std::int64_t window_ms = seconds_to_ms(definition.persistence.window_seconds);
  const std::int64_t release_ms = seconds_to_ms(definition.persistence.release_seconds);
  const std::int64_t cooldown_ms = seconds_to_ms(definition.cooldown.seconds);
  const std::int64_t now_mono = input.now_mono_ms;
  const std::int64_t now_utc = input.now_utc_ms;

  const auto apply_signal = [&instance, signal](bool reset_confidence) {
    if (signal == nullptr) {
      return;
    }
    if (reset_confidence) {
      instance.confidence_sum = 0.0;
      instance.confidence_count = 0;
    }
    instance.zone_id = signal->zone_id;
    instance.reason = signal->reason;
    instance.metrics = signal->metrics;
    instance.track_ids = extract_track_ids(*signal);
    const auto confidence = signal->metrics.find("confidence");
    if (confidence != signal->metrics.end() && confidence->is_number()) {
      instance.confidence_sum += confidence->get<double>();
      ++instance.confidence_count;
    }
  };
  const auto prune_hits = [&instance, now_mono, window_ms] {
    instance.hits.erase(
        std::remove_if(instance.hits.begin(), instance.hits.end(),
                       [now_mono, window_ms](std::int64_t hit) {
                         return now_mono - hit > window_ms;
                       }),
        instance.hits.end());
  };
  const auto recompute_score = [&instance, &definition] {
    const double mean_confidence =
        instance.confidence_count > 0
            ? instance.confidence_sum / static_cast<double>(instance.confidence_count)
            : 0.0;
    double baseline_score = 0.0;
    if (definition.use_baseline) {
      const auto it = instance.metrics.find("baseline_score");
      if (it != instance.metrics.end() && it->is_number()) {
        baseline_score = it->get<double>();
      }
    }
    instance.score = compute_rule_score(
        mean_confidence, definition.params.min_confidence,
        static_cast<double>(instance.observed_hits),
        static_cast<double>(definition.persistence.min_hits), baseline_score);
  };
  const auto confirm = [&] {
    instance.state = InstanceState::active;
    instance.active_since_mono_ms = now_mono;
    instance.started_utc_ms = now_utc;
    instance.observed_hits = static_cast<std::uint64_t>(instance.hits.size());
    instance.event_id = options_.event_id_factory();
    instance.severity = definition.severity;
    instance.escalated = false;
    instance.last_update_emit_mono_ms = now_mono;
    recompute_score();
    events.push_back(make_event(RuleEventKind::confirmed, runtime, instance, now_utc));
  };

  if (instance.state == InstanceState::cooldown) {
    if (now_mono < instance.cooldown_until_mono_ms) {
      return;
    }
    instance.state = InstanceState::idle;
    instance.hits.clear();
  }

  if (instance.state == InstanceState::idle) {
    if (!matched) {
      return;
    }
    instance.state = InstanceState::candidate;
    instance.hits.clear();
    instance.hits.push_back(now_mono);
    instance.last_match_mono_ms = now_mono;
    apply_signal(true);
    if (instance.hits.size() >=
        static_cast<std::size_t>(definition.persistence.min_hits)) {
      confirm();
    }
    return;
  }

  if (instance.state == InstanceState::candidate) {
    if (matched) {
      instance.hits.push_back(now_mono);
      prune_hits();
      instance.last_match_mono_ms = now_mono;
      apply_signal(false);
      if (instance.hits.size() >=
          static_cast<std::size_t>(definition.persistence.min_hits)) {
        confirm();
      }
    } else {
      prune_hits();
      if (now_mono - instance.last_match_mono_ms >= release_ms) {
        instance.state = InstanceState::idle;
        instance.hits.clear();
      }
    }
    return;
  }

  // ACTIVE
  if (matched) {
    instance.last_match_mono_ms = now_mono;
    ++instance.observed_hits;
    apply_signal(false);
    const std::int64_t max_event_ms = seconds_to_ms(definition.max_event_seconds);
    if (max_event_ms > 0 && now_mono - instance.active_since_mono_ms >= max_event_ms) {
      // Fresh event/snapshot/clip while the subject remains matched (Section
      // 6.8/6.11 repeated-clip support). The new event inherits the active
      // state without entering cooldown.
      events.push_back(make_event(RuleEventKind::closed, runtime, instance, now_utc));
      instance.active_since_mono_ms = now_mono;
      instance.started_utc_ms = now_utc;
      instance.event_id = options_.event_id_factory();
      instance.severity = definition.severity;
      instance.escalated = false;
      instance.observed_hits = 1;
      instance.last_update_emit_mono_ms = now_mono;
      instance.hits.clear();
      instance.hits.push_back(now_mono);
      recompute_score();
      events.push_back(make_event(RuleEventKind::confirmed, runtime, instance, now_utc));
      return;
    }
    bool force_emit = false;
    if (!instance.escalated && definition.escalate_after_seconds > 0.0) {
      const std::int64_t escalate_ms = seconds_to_ms(definition.escalate_after_seconds);
      if (now_mono - instance.active_since_mono_ms >= escalate_ms) {
        instance.severity = next_severity(instance.severity);
        instance.escalated = true;
        force_emit = true;
      }
    }
    if (force_emit ||
        now_mono - instance.last_update_emit_mono_ms >= options_.active_update_interval_ms) {
      instance.last_update_emit_mono_ms = now_mono;
      recompute_score();
      events.push_back(make_event(RuleEventKind::updated, runtime, instance, now_utc));
    }
    return;
  }

  if (now_mono - instance.last_match_mono_ms >= release_ms) {
    events.push_back(make_event(RuleEventKind::closed, runtime, instance, now_utc));
    instance.state = InstanceState::cooldown;
    instance.cooldown_until_mono_ms = now_mono + cooldown_ms;
    if (definition.cooldown.scope == CooldownScope::zone) {
      zone_cooldowns_[definition.id + "|" + instance.zone_id] =
          instance.cooldown_until_mono_ms;
    } else if (definition.cooldown.scope == CooldownScope::rule) {
      rule_cooldowns_[definition.id] = instance.cooldown_until_mono_ms;
    }
  }
}

std::vector<RuleEvent> RuleEngine::process(const RuleFrameInput& input) {
  std::vector<RuleEvent> events;
  for (RuleRuntime& runtime : rules_) {
    if (!runtime.definition.enabled) {
      continue;
    }
    const bool schedule_active =
        runtime.schedule == nullptr || runtime.schedule->active_at(input.now_utc_ms);
    std::map<std::string, RuleSignal> signals;
    if (schedule_active) {
      signals = evaluate_signals(runtime, input);
    }
    for (auto& [key, instance] : runtime.instances) {
      const auto signal_it = signals.find(key);
      std::optional<RuleSignal> matched_signal;
      if (signal_it != signals.end()) {
        matched_signal = std::move(signal_it->second);
        signals.erase(signal_it);
      }
      advance(runtime, instance, matched_signal.has_value() ? &*matched_signal : nullptr, input,
              events);
    }
    for (auto it = runtime.instances.begin(); it != runtime.instances.end();) {
      if (it->second.state == InstanceState::idle) {
        it = runtime.instances.erase(it);
      } else {
        ++it;
      }
    }
    for (auto& [key, signal] : signals) {
      if (!signal.matched) {
        continue;
      }
      if (suppressed_by_scope(runtime, signal, input.now_mono_ms)) {
        continue;
      }
      Instance instance;
      instance.subject_key = key;
      instance.zone_id = signal.zone_id;
      advance(runtime, instance, &signal, input, events);
      if (instance.state != InstanceState::idle) {
        runtime.instances.emplace(key, std::move(instance));
      }
    }
  }
  return events;
}

std::vector<RuleEvent> RuleEngine::shutdown(std::int64_t now_mono_ms, std::int64_t now_utc_ms) {
  std::vector<RuleEvent> events;
  for (RuleRuntime& runtime : rules_) {
    for (auto& [key, instance] : runtime.instances) {
      (void)key;
      if (instance.state == InstanceState::active) {
        events.push_back(make_event(RuleEventKind::closed, runtime, instance, now_utc_ms));
      }
    }
    runtime.instances.clear();
  }
  zone_cooldowns_.clear();
  rule_cooldowns_.clear();
  (void)now_mono_ms;
  return events;
}

std::size_t RuleEngine::active_instance_count() const {
  std::size_t count = 0;
  for (const RuleRuntime& runtime : rules_) {
    for (const auto& [key, instance] : runtime.instances) {
      (void)key;
      if (instance.state == InstanceState::active) {
        ++count;
      }
    }
  }
  return count;
}

std::size_t RuleEngine::instance_count() const {
  std::size_t count = 0;
  for (const RuleRuntime& runtime : rules_) {
    count += runtime.instances.size();
  }
  return count;
}

}  // namespace sentinel::rules
