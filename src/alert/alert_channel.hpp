#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "alert/alert_config.hpp"
#include "alert/alert_types.hpp"
#include "store/alert_repo.hpp"
#include "store/event_repo.hpp"

namespace sentinel::alert {

struct AlertSendOutcome {
  enum class Kind { sent, retryable, permanent };
  Kind kind = Kind::permanent;
  int http_status = 0;
  std::string error;
  std::optional<std::int64_t> retry_after_seconds;
};

struct ChannelSendContext {
  AlertChannelConfig channel;
  std::filesystem::path data_dir;
  std::string site_name;
  std::string site_timezone = "UTC";
  std::string telegram_api_base = "https://api.telegram.org";
  IHttpClient* http = nullptr;
};

// Classifies a transport/HTTP response per Section 6.12: 2xx -> sent;
// transport errors, 408/425/429/5xx -> retryable (Retry-After honored for
// 429); other 4xx and Telegram ok=false business errors -> permanent.
AlertSendOutcome classify_http_response(const HttpResponse& response, bool telegram);

// Renders the message/payload and performs one delivery attempt. Telegram uses
// sendPhoto/sendVideo multipart uploads (text-only sendMessage fallback when
// the snapshot is unavailable); webhooks POST the event JSON with HMAC-SHA256
// signature headers.
AlertSendOutcome send_alert(const ChannelSendContext& context, const store::AlertRecord& alert,
                            const store::EventRecord& event);

}  // namespace sentinel::alert
