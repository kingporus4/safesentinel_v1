#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "alert/alert_types.hpp"
#include "store/event_repo.hpp"

namespace sentinel::alert {

struct TemplateContext {
  std::string site_name;
  std::string site_timezone = "UTC";
  const store::EventRecord* event = nullptr;
  AlertPurpose purpose = AlertPurpose::alert;
};

// Placeholders: {site}, {camera}, {camera_id}, {rule}, {rule_id}, {zone},
// {severity}, {score}, {reason}, {local_time}, {started_at}, {closed_at},
// {metrics_summary}, {event_id}, {snapshot}, {clip}, {purpose}. Unknown
// placeholders are left untouched.
std::string render_alert_template(std::string_view tmpl, const TemplateContext& context);

// Built-in caption/message template when a channel configures none.
std::string default_alert_message(const TemplateContext& context);

// Idempotency key: event_id + ":" + channel_id + ":" + purpose (Section 6.12).
std::string build_idempotency_key(std::string_view event_id, std::string_view channel_id,
                                  AlertPurpose purpose);

// Event JSON payload (Section 7.3) for webhooks and generic integrations.
nlohmann::json build_event_payload(const store::EventRecord& event, std::string_view site_name,
                                   AlertPurpose purpose, std::string_view public_base_url = {},
                                   const std::optional<std::string>& snapshot_base64 = std::nullopt);

std::string base64_encode(std::string_view bytes);

// hex(HMAC-SHA256(secret, timestamp + "." + body)); sent as
// X-SafeSentinel-Signature together with X-SafeSentinel-Timestamp.
std::string build_webhook_signature(std::string_view secret, std::string_view timestamp,
                                    std::string_view body);

struct MultipartFile {
  std::string field_name;
  std::string filename;
  std::string content_type;
  std::string data;
};

std::string make_multipart_boundary();
std::string build_multipart_body(std::string_view boundary,
                                 const std::vector<std::pair<std::string, std::string>>& fields,
                                 const MultipartFile* file);

// Truncates UTF-8 text to at most max_bytes without splitting a code point.
std::string truncate_utf8(std::string_view text, std::size_t max_bytes);

}  // namespace sentinel::alert
