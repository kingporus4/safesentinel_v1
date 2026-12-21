#include "alert/alert_channel.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "alert/alert_payload.hpp"
#include "core/time.hpp"

namespace sentinel::alert {
namespace {

using nlohmann::json;

std::string sanitize_error(std::string_view text) {
  constexpr std::size_t kMaxLength = 300;
  std::string out;
  out.reserve(std::min(text.size(), kMaxLength));
  for (const char ch : text.substr(0, kMaxLength)) {
    out.push_back((ch == '\r' || ch == '\n' || ch == '\t') ? ' ' : ch);
  }
  return out;
}

bool read_binary_file(const std::filesystem::path& path, std::string& out) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    return false;
  }
  out.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
  return !out.empty();
}

std::string strip_trailing_slashes(std::string text) {
  while (!text.empty() && text.back() == '/') {
    text.pop_back();
  }
  return text;
}

std::string mime_for_clip(const std::filesystem::path& path) {
  std::string extension = path.extension().string();
  std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  if (extension == ".mp4") {
    return "video/mp4";
  }
  if (extension == ".avi") {
    return "video/x-msvideo";
  }
  return "application/octet-stream";
}

}  // namespace

AlertSendOutcome classify_http_response(const HttpResponse& response, bool telegram) {
  AlertSendOutcome outcome;
  if (!response.transport_ok) {
    outcome.kind = AlertSendOutcome::Kind::retryable;
    outcome.error = sanitize_error(response.error.empty() ? "transport error" : response.error);
    return outcome;
  }
  outcome.http_status = response.status;
  const std::optional<std::int64_t> retry_after =
      response.retry_after.has_value() ? parse_retry_after_seconds(*response.retry_after)
                                       : std::nullopt;
  if (response.status >= 200 && response.status < 300) {
    if (telegram && !response.body.empty()) {
      try {
        const json body = json::parse(response.body);
        if (body.is_object() && body.contains("ok") && body.at("ok").is_boolean() &&
            !body.at("ok").get<bool>()) {
          const int code = body.value("error_code", response.status);
          outcome.http_status = code;
          outcome.error =
              sanitize_error(body.value("description", std::string("telegram API error")));
          std::optional<std::int64_t> effective_retry_after = retry_after;
          if (body.contains("parameters") && body.at("parameters").is_object()) {
            const json& parameters = body.at("parameters");
            if (parameters.contains("retry_after") &&
                parameters.at("retry_after").is_number_integer()) {
              effective_retry_after = parameters.at("retry_after").get<std::int64_t>();
            }
          }
          if (code == 408 || code == 429 || code >= 500) {
            outcome.kind = AlertSendOutcome::Kind::retryable;
            outcome.retry_after_seconds = effective_retry_after;
          } else {
            outcome.kind = AlertSendOutcome::Kind::permanent;
          }
          return outcome;
        }
      } catch (const std::exception&) {
        // Non-JSON 2xx body: treat as delivered.
      }
    }
    outcome.kind = AlertSendOutcome::Kind::sent;
    return outcome;
  }
  const std::string detail = response.body.empty() ? std::string{} : sanitize_error(response.body);
  outcome.error = "HTTP " + std::to_string(response.status) +
                  (detail.empty() ? std::string{} : ": " + detail);
  if (response.status == 408 || response.status == 425 || response.status == 429 ||
      response.status >= 500) {
    outcome.kind = AlertSendOutcome::Kind::retryable;
    outcome.retry_after_seconds = retry_after;
  } else {
    outcome.kind = AlertSendOutcome::Kind::permanent;
  }
  return outcome;
}

AlertSendOutcome send_alert(const ChannelSendContext& context, const store::AlertRecord& alert,
                            const store::EventRecord& event) {
  AlertSendOutcome outcome;
  if (!context.channel.resolved) {
    outcome.kind = AlertSendOutcome::Kind::permanent;
    outcome.error = context.channel.resolution_error.empty()
                        ? "alert channel is not configured"
                        : context.channel.resolution_error;
    return outcome;
  }
  if (context.http == nullptr) {
    outcome.kind = AlertSendOutcome::Kind::permanent;
    outcome.error = "HTTP client is not available";
    return outcome;
  }
  const AlertChannelConfig& channel = context.channel;
  const AlertPurpose purpose = parse_purpose(alert.purpose).value_or(AlertPurpose::alert);
  const TemplateContext template_context{context.site_name, context.site_timezone, &event,
                                         purpose};
  const std::string message =
      channel.message_template.empty()
          ? default_alert_message(template_context)
          : render_alert_template(channel.message_template, template_context);

  if (channel.type == ChannelType::telegram) {
    const std::string prefix = strip_trailing_slashes(context.telegram_api_base) + "/bot" +
                               channel.bot_token + "/";
    const std::string caption = truncate_utf8(message, 1024);
    HttpRequest request;
    request.timeout_ms = channel.timeout_seconds * 1000;

    const auto build_upload = [&](const std::string& method, const std::string& field_name,
                                  const std::string& filename, const std::string& content_type,
                                  std::string file_data) {
      MultipartFile file{field_name, filename, content_type, std::move(file_data)};
      const std::string boundary = make_multipart_boundary();
      request.url = prefix + method;
      request.headers.emplace_back("Content-Type",
                                   "multipart/form-data; boundary=" + boundary);
      request.body = build_multipart_body(
          boundary, {{"chat_id", channel.chat_id}, {"caption", caption}}, &file);
    };

    bool prepared = false;
    if (purpose == AlertPurpose::clip_ready) {
      std::string data;
      if (!event.clip_path.has_value() ||
          !read_binary_file(context.data_dir / *event.clip_path, data)) {
        outcome.kind = AlertSendOutcome::Kind::permanent;
        outcome.error = "clip file is not available for Telegram sendVideo";
        return outcome;
      }
      const std::filesystem::path clip_path(*event.clip_path);
      build_upload("sendVideo", "video", event.id + clip_path.extension().string(),
                   mime_for_clip(clip_path), std::move(data));
      prepared = true;
    } else if (purpose == AlertPurpose::alert && channel.attach_snapshot &&
               event.snapshot_path.has_value()) {
      std::string data;
      if (read_binary_file(context.data_dir / *event.snapshot_path, data)) {
        build_upload("sendPhoto", "photo", event.id + ".jpg", "image/jpeg", std::move(data));
        prepared = true;
      }
    }
    if (!prepared) {
      const json body{{"chat_id", channel.chat_id},
                      {"text", message},
                      {"disable_web_page_preview", true}};
      request.url = prefix + "sendMessage";
      request.headers.emplace_back("Content-Type", "application/json");
      request.body = body.dump();
    }
    return classify_http_response(context.http->send(request), /*telegram=*/true);
  }

  // Generic webhook: event JSON with HMAC-SHA256 signature headers.
  std::optional<std::string> snapshot_base64;
  if (channel.include_snapshot_base64 && event.snapshot_path.has_value()) {
    std::string bytes;
    if (read_binary_file(context.data_dir / *event.snapshot_path, bytes)) {
      snapshot_base64 = base64_encode(bytes);
    }
  }
  const json payload = build_event_payload(event, context.site_name, purpose,
                                           channel.public_base_url, snapshot_base64);
  const std::string body = payload.dump();
  const std::string timestamp = std::to_string(core::utc_now_ms() / 1000);
  HttpRequest request;
  request.url = channel.url;
  request.timeout_ms = channel.timeout_seconds * 1000;
  request.headers.emplace_back("Content-Type", "application/json");
  request.headers.emplace_back("X-SafeSentinel-Timestamp", timestamp);
  request.headers.emplace_back("X-SafeSentinel-Signature",
                               build_webhook_signature(channel.secret, timestamp, body));
  request.headers.emplace_back("X-SafeSentinel-Event", event.id);
  request.headers.emplace_back("X-SafeSentinel-Purpose", std::string(to_string(purpose)));
  for (const auto& [name, value] : channel.headers) {
    request.headers.emplace_back(name, value);
  }
  request.body = body;
  return classify_http_response(context.http->send(request), /*telegram=*/false);
}

}  // namespace sentinel::alert
