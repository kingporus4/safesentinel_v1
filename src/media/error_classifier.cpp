#include "media/error_classifier.hpp"

#include <cctype>

namespace sentinel::media {
namespace {

std::string_view trim(std::string_view text) {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
    text.remove_prefix(1);
  }
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
    text.remove_suffix(1);
  }
  return text;
}

bool contains(std::string_view haystack, std::string_view needle) {
  return haystack.find(needle) != std::string_view::npos;
}

std::string_view event_value(std::string_view line) {
  if (line.size() < 6 || line.substr(0, 6) != "SMEDIA") {
    return {};
  }
  const std::string_view rest = trim(line.substr(6));
  const std::string_view prefix = "event=";
  if (rest.substr(0, prefix.size()) != prefix) {
    return {};
  }
  std::string_view value = rest.substr(prefix.size());
  const auto end = value.find_first_of(" \t\r\n");
  if (end != std::string_view::npos) {
    value = value.substr(0, end);
  }
  return value;
}

std::string extract_message(std::string_view line) {
  const auto pos = line.find("message=");
  if (pos == std::string_view::npos) {
    return std::string(trim(line));
  }
  std::string message(trim(line.substr(pos + 8)));
  for (char& c : message) {
    if (c == '\r' || c == '\n' || c == '\t') {
      c = ' ';
    }
  }
  return message;
}

bool looks_like_auth_failure(std::string_view line) {
  return contains(line, "401 Unauthorized") || contains(line, "403 Forbidden") ||
         (contains(line, "401 ") && contains(line, "Unauthorized")) ||
         (contains(line, "403 ") && contains(line, "Forbidden"));
}

}  // namespace

ChildEvent classify_child_line(std::string_view line) {
  ChildEvent event;
  line = trim(line);
  if (line.empty()) {
    return event;
  }

  const std::string_view kind = event_value(line);
  if (!kind.empty()) {
    if (kind == "auth") {
      event.kind = ChildEventKind::auth_error;
    } else if (kind == "decode_error") {
      event.kind = ChildEventKind::decode_error;
    } else if (kind == "fatal") {
      event.kind = ChildEventKind::fatal_error;
    } else if (kind == "info" || kind == "connected" || kind == "state") {
      event.kind = ChildEventKind::info;
    }
    if (event.kind != ChildEventKind::ignored) {
      event.message = extract_message(line);
      return event;
    }
  }

  if (looks_like_auth_failure(line)) {
    event.kind = ChildEventKind::auth_error;
    event.message = std::string(line);
  }
  return event;
}

}  // namespace sentinel::media
