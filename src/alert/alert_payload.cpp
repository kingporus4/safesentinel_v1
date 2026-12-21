#include "alert/alert_payload.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <utility>

#include "core/crypto.hpp"
#include "core/time.hpp"

namespace sentinel::alert {
namespace {

using nlohmann::json;

std::string format_local_or_utc(std::string_view utc_text, std::string_view timezone) {
  const auto parsed = core::parse_utc_ms(utc_text);
  if (!parsed) {
    return std::string(utc_text);
  }
  const auto local = core::format_local_ms(parsed.value(), timezone);
  return local ? local.value() : std::string(utc_text);
}

std::string metrics_summary(const store::EventRecord& event) {
  if (!event.metrics_json.has_value() || event.metrics_json->empty()) {
    return {};
  }
  try {
    const json metrics = json::parse(*event.metrics_json);
    if (!metrics.is_object()) {
      return *event.metrics_json;
    }
    std::string summary;
    for (const auto& [key, value] : metrics.items()) {
      if (!summary.empty()) {
        summary += ", ";
      }
      summary += key + "=";
      summary += value.is_string() ? value.get<std::string>() : value.dump();
    }
    return summary;
  } catch (const std::exception&) {
    return *event.metrics_json;
  }
}

std::map<std::string, std::string> build_placeholders(const TemplateContext& context) {
  std::map<std::string, std::string> values;
  values["site"] = context.site_name;
  values["purpose"] = std::string(to_string(context.purpose));
  if (context.event == nullptr) {
    return values;
  }
  const store::EventRecord& event = *context.event;
  values["camera"] = event.camera_id;
  values["camera_id"] = event.camera_id;
  values["rule"] = event.rule_name;
  values["rule_id"] = event.rule_id;
  values["rule_type"] = event.rule_type;
  values["zone"] = event.zone_id.value_or("");
  values["severity"] = event.severity;
  values["event_id"] = event.id;
  values["started_at"] = event.started_at_utc;
  values["local_time"] = format_local_or_utc(event.started_at_utc, context.site_timezone);
  values["closed_at"] = event.closed_at_utc.value_or("");
  values["reason"] = event.reason.value_or("");
  values["metrics_summary"] = metrics_summary(event);
  values["snapshot"] = event.snapshot_path.value_or("");
  values["clip"] = event.clip_path.value_or("");
  values["score"] = event.score.has_value()
                        ? std::to_string(*event.score)
                        : std::string();
  return values;
}

}  // namespace

std::string render_alert_template(std::string_view tmpl, const TemplateContext& context) {
  const std::map<std::string, std::string> values = build_placeholders(context);
  std::string out;
  out.reserve(tmpl.size());
  std::size_t position = 0;
  while (position < tmpl.size()) {
    const char ch = tmpl[position];
    if (ch != '{') {
      out.push_back(ch);
      ++position;
      continue;
    }
    const std::size_t close = tmpl.find('}', position + 1);
    if (close == std::string_view::npos) {
      out.append(tmpl.substr(position));
      break;
    }
    const std::string name(tmpl.substr(position + 1, close - position - 1));
    const auto it = values.find(name);
    if (it != values.end()) {
      out += it->second;
    } else {
      out.append(tmpl.substr(position, close - position + 1));
    }
    position = close + 1;
  }
  return out;
}

std::string default_alert_message(const TemplateContext& context) {
  switch (context.purpose) {
    case AlertPurpose::alert:
      return render_alert_template(
          "[{severity}] {rule} at {camera} ({site}) - {local_time}\n{reason}\nEvent: {event_id}",
          context);
    case AlertPurpose::clip_ready:
      return render_alert_template(
          "Clip ready: {rule} at {camera} ({site}) - {local_time}\nEvent: {event_id}", context);
    case AlertPurpose::event_closed:
      return render_alert_template(
          "Event closed: {rule} at {camera} ({site}) - started {local_time}, closed {closed_at}\n"
          "Event: {event_id}",
          context);
  }
  return {};
}

std::string build_idempotency_key(std::string_view event_id, std::string_view channel_id,
                                  AlertPurpose purpose) {
  return std::string(event_id) + ":" + std::string(channel_id) + ":" +
         std::string(to_string(purpose));
}

nlohmann::json build_event_payload(const store::EventRecord& event, std::string_view site_name,
                                   AlertPurpose purpose, std::string_view public_base_url,
                                   const std::optional<std::string>& snapshot_base64) {
  json payload;
  payload["schema_version"] = "1.0";
  payload["event_id"] = event.id;
  payload["purpose"] = std::string(to_string(purpose));
  payload["site"] = std::string(site_name);
  payload["camera_id"] = event.camera_id;
  payload["zone_id"] = event.zone_id.has_value() ? json(*event.zone_id) : json(nullptr);
  payload["rule_id"] = event.rule_id;
  payload["rule_name"] = event.rule_name;
  payload["rule_type"] = event.rule_type;
  payload["severity"] = event.severity;
  payload["score"] = event.score.has_value() ? json(*event.score) : json(nullptr);
  payload["reason"] = event.reason.has_value() ? json(*event.reason) : json(nullptr);
  payload["started_at_utc"] = event.started_at_utc;
  payload["started_at_local"] =
      event.started_at_local.has_value() ? json(*event.started_at_local) : json(nullptr);
  payload["closed_at_utc"] =
      event.closed_at_utc.has_value() ? json(*event.closed_at_utc) : json(nullptr);
  payload["event_state"] = event.event_state;
  payload["operator_status"] = event.operator_status;

  json subjects = json::array();
  if (event.subjects_json.has_value() && !event.subjects_json->empty()) {
    try {
      subjects = json::parse(*event.subjects_json);
    } catch (const std::exception&) {
      subjects = json::array();
    }
  }
  payload["subjects"] = std::move(subjects);

  json metrics = json::object();
  if (event.metrics_json.has_value() && !event.metrics_json->empty()) {
    try {
      metrics = json::parse(*event.metrics_json);
    } catch (const std::exception&) {
      metrics = json::object();
    }
  }
  payload["metrics"] = std::move(metrics);

  json evidence = json::object();
  evidence["snapshot"] =
      event.snapshot_path.has_value() ? json(*event.snapshot_path) : json(nullptr);
  evidence["clip"] = event.clip_path.has_value() ? json(*event.clip_path) : json(nullptr);
  evidence["clip_status"] = event.clip_status;
  const auto join_url = [public_base_url](const std::string& relative) {
    if (public_base_url.empty()) {
      return std::string{};
    }
    std::string base(public_base_url);
    while (!base.empty() && base.back() == '/') {
      base.pop_back();
    }
    if (!relative.empty() && relative.front() == '/') {
      return base + relative;
    }
    return base + "/" + relative;
  };
  if (event.snapshot_path.has_value() && !event.snapshot_path->empty()) {
    const std::string url = join_url(*event.snapshot_path);
    if (!url.empty()) {
      evidence["snapshot_url"] = url;
    }
  }
  if (event.clip_path.has_value() && !event.clip_path->empty()) {
    const std::string url = join_url(*event.clip_path);
    if (!url.empty()) {
      evidence["clip_url"] = url;
    }
  }
  if (snapshot_base64.has_value()) {
    evidence["snapshot_base64"] = *snapshot_base64;
  }
  payload["evidence"] = std::move(evidence);

  payload["model_id"] = event.model_id.has_value() ? json(*event.model_id) : json(nullptr);
  payload["config_version"] =
      event.config_version.has_value() ? json(*event.config_version) : json(nullptr);
  payload["notified"] = event.notified;
  payload["acknowledged_at_utc"] = event.acknowledged_at_utc.has_value()
                                       ? json(*event.acknowledged_at_utc)
                                       : json(nullptr);
  payload["acknowledged_by"] =
      event.acknowledged_by.has_value() ? json(*event.acknowledged_by) : json(nullptr);
  json verification = nullptr;
  if (event.verification_json.has_value() && !event.verification_json->empty()) {
    try {
      verification = json::parse(*event.verification_json);
    } catch (const std::exception&) {
      verification = nullptr;
    }
  }
  payload["verification"] = std::move(verification);
  return payload;
}

std::string base64_encode(std::string_view bytes) {
  static constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((bytes.size() + 2U) / 3U) * 4U);
  std::size_t index = 0;
  while (index + 2 < bytes.size()) {
    const std::uint32_t triple =
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[index])) << 16U) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[index + 1])) << 8U) |
        static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[index + 2]));
    out.push_back(kAlphabet[(triple >> 18U) & 0x3FU]);
    out.push_back(kAlphabet[(triple >> 12U) & 0x3FU]);
    out.push_back(kAlphabet[(triple >> 6U) & 0x3FU]);
    out.push_back(kAlphabet[triple & 0x3FU]);
    index += 3;
  }
  const std::size_t remaining = bytes.size() - index;
  if (remaining == 1) {
    const std::uint32_t value =
        static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[index]));
    out.push_back(kAlphabet[(value >> 2U) & 0x3FU]);
    out.push_back(kAlphabet[(value << 4U) & 0x3FU]);
    out.push_back('=');
    out.push_back('=');
  } else if (remaining == 2) {
    const std::uint32_t value =
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[index])) << 8U) |
        static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[index + 1]));
    out.push_back(kAlphabet[(value >> 10U) & 0x3FU]);
    out.push_back(kAlphabet[(value >> 4U) & 0x3FU]);
    out.push_back(kAlphabet[(value << 2U) & 0x3FU]);
    out.push_back('=');
  }
  return out;
}

std::string build_webhook_signature(std::string_view secret, std::string_view timestamp,
                                    std::string_view body) {
  std::string message(timestamp);
  message.push_back('.');
  message.append(body);
  return core::crypto::hmac_sha256_hex(secret, message);
}

std::string make_multipart_boundary() {
  const auto random = core::crypto::random_hex(12);
  return "----SafeSentinelBoundary" + (random ? random.value() : std::string("000000000000"));
}

std::string build_multipart_body(std::string_view boundary,
                                 const std::vector<std::pair<std::string, std::string>>& fields,
                                 const MultipartFile* file) {
  std::string body;
  for (const auto& [name, value] : fields) {
    body += "--";
    body += boundary;
    body += "\r\nContent-Disposition: form-data; name=\"";
    body += name;
    body += "\"\r\n\r\n";
    body += value;
    body += "\r\n";
  }
  if (file != nullptr) {
    body += "--";
    body += boundary;
    body += "\r\nContent-Disposition: form-data; name=\"";
    body += file->field_name;
    body += "\"; filename=\"";
    body += file->filename;
    body += "\"\r\nContent-Type: ";
    body += file->content_type;
    body += "\r\n\r\n";
    body += file->data;
    body += "\r\n";
  }
  body += "--";
  body += boundary;
  body += "--\r\n";
  return body;
}

std::string truncate_utf8(std::string_view text, std::size_t max_bytes) {
  if (text.size() <= max_bytes) {
    return std::string(text);
  }
  std::size_t length = max_bytes;
  // Back up over UTF-8 continuation bytes to avoid splitting a code point.
  while (length > 0 && (static_cast<unsigned char>(text[length]) & 0xC0U) == 0x80U) {
    --length;
  }
  return std::string(text.substr(0, length));
}

}  // namespace sentinel::alert
