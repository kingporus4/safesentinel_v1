#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "store/event_repo.hpp"
#include "store/health_repo.hpp"

namespace sentinel::api {

// Plain-language Guard Co-Pilot views (Section 2.8). Alert cards never expose
// track ids, z-scores, model names or error codes.
nlohmann::json build_guard_overview(const nlohmann::json& document, store::EventRepo& events,
                                    store::HealthRepo& health, std::int64_t now_utc_ms,
                                    std::optional<double> disk_usage_ratio);
nlohmann::json build_alert_card(const nlohmann::json& document, const store::EventRecord& event);
nlohmann::json build_notifications(const nlohmann::json& document, store::EventRepo& events,
                                   std::int64_t now_utc_ms);

nlohmann::json build_guard_shift_summary(const nlohmann::json& document, store::EventRepo& events,
                                         std::int64_t now_utc_ms);

// "2:44 AM" style local time for an ISO-8601 UTC timestamp in `timezone`.
std::string format_plain_time(std::string_view utc_text, std::string_view timezone);

// Current site shift (Section 2.8 item 6) or nullopt when no shift is active.
std::optional<nlohmann::json> current_shift_json(const nlohmann::json& document,
                                                 std::int64_t now_utc_ms);

}  // namespace sentinel::api
