#include "core/redact.hpp"

#include <cctype>
#include <string>
#include <string_view>

namespace sentinel::core::redact {
namespace {

std::string normalize_key(std::string_view key) {
  std::string out;
  out.reserve(key.size());
  for (const char c : key) {
    if (c == '-' || c == '.' || c == ' ' || c == ':') {
      out.push_back('_');
    } else {
      out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
  }
  return out;
}

bool is_key_char(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-' || c == '.';
}

bool is_value_delimiter(char c) {
  switch (c) {
    case ' ':
    case '\t':
    case '\r':
    case '\n':
    case '"':
    case '\'':
    case '<':
    case '>':
    case ',':
    case ';':
    case '}':
    case '&':
    case '#':
      return true;
    default:
      return false;
  }
}

bool is_colon_value_delimiter(char c) {
  switch (c) {
    case '\r':
    case '\n':
    case '"':
    case '\'':
    case '<':
    case '>':
    case '}':
    case ',':
    case ';':
    case ')':
      return true;
    default:
      return false;
  }
}

char ascii_lower(char c) {
  return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

bool starts_with_ci(std::string_view text, std::size_t pos, std::string_view needle) {
  if (pos + needle.size() > text.size()) {
    return false;
  }
  for (std::size_t i = 0; i < needle.size(); ++i) {
    if (ascii_lower(text[pos + i]) != ascii_lower(needle[i])) {
      return false;
    }
  }
  return true;
}

bool is_telegram_token_char(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-';
}

// Matches "bot<digits>:<token>" starting at pos; returns bytes consumed or 0.
std::size_t match_telegram_bot_token(std::string_view input, std::size_t pos) {
  if (!starts_with_ci(input, pos, "bot")) {
    return 0;
  }
  std::size_t cursor = pos + 3;
  const std::size_t digits_start = cursor;
  while (cursor < input.size() && std::isdigit(static_cast<unsigned char>(input[cursor])) != 0) {
    ++cursor;
  }
  if (cursor == digits_start || cursor >= input.size() || input[cursor] != ':') {
    return 0;
  }
  ++cursor;
  const std::size_t token_start = cursor;
  while (cursor < input.size() && is_telegram_token_char(input[cursor])) {
    ++cursor;
  }
  constexpr std::size_t kMinTokenChars = 8;
  if (cursor - token_start < kMinTokenChars) {
    return 0;
  }
  return cursor - pos;
}

// Redacts the userinfo component of "scheme://user:pass@host" starting at the
// "://" separator. Returns bytes consumed from pos (always >= 3).
std::size_t redact_url_authority(std::string_view input, std::size_t pos, std::string& out) {
  out += input.substr(pos, 3);  // "://"
  const std::size_t authority_start = pos + 3;
  std::size_t authority_end = authority_start;
  while (authority_end < input.size()) {
    const char c = input[authority_end];
    if (c == '/' || c == '?' || c == '#' || c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
        c == '"' || c == '\'' || c == '<' || c == '>' || c == '}' || c == ',') {
      break;
    }
    ++authority_end;
  }
  std::size_t at_pos = std::string_view::npos;
  for (std::size_t i = authority_start; i < authority_end; ++i) {
    if (input[i] == '@') {
      at_pos = i;
    }
  }
  if (at_pos == std::string_view::npos) {
    return 3;
  }
  out += kMarker;
  out.push_back('@');
  return at_pos + 1 - pos;
}

// Detects "<key>=<value>", "<key>: <value>", and quoted JSON-like variants for
// sensitive keys starting at pos. On a match appends the redacted text to out
// and stores the next input position in next.
bool try_redact_assignment(std::string_view input, std::size_t pos, std::string& out,
                           std::size_t& next) {
  const std::size_t n = input.size();
  const char open_quote = (input[pos] == '"' || input[pos] == '\'') ? input[pos] : '\0';
  const std::size_t key_start = pos + (open_quote != '\0' ? 1U : 0U);
  if (key_start >= n || !is_key_char(input[key_start])) {
    return false;
  }
  if (open_quote == '\0' && pos > 0 && is_key_char(input[pos - 1])) {
    return false;
  }
  std::size_t key_end = key_start;
  while (key_end < n && is_key_char(input[key_end])) {
    ++key_end;
  }
  const std::size_t key_len = key_end - key_start;
  if (open_quote != '\0') {
    if (key_end >= n || input[key_end] != open_quote) {
      return false;
    }
    ++key_end;
  }
  std::size_t sep = key_end;
  while (sep < n && (input[sep] == ' ' || input[sep] == '\t')) {
    ++sep;
  }
  if (sep >= n || (input[sep] != '=' && input[sep] != ':')) {
    return false;
  }
  if (!is_sensitive_key(input.substr(key_start, key_len))) {
    return false;
  }
  const char separator = input[sep];
  std::size_t value_start = sep + 1;
  while (value_start < n && (input[value_start] == ' ' || input[value_start] == '\t')) {
    ++value_start;
  }
  if (value_start >= n) {
    return false;
  }

  const char value_quote =
      (input[value_start] == '"' || input[value_start] == '\'') ? input[value_start] : '\0';
  if (value_quote != '\0') {
    std::size_t cursor = value_start + 1;
    bool closed = false;
    while (cursor < n) {
      if (input[cursor] == '\\' && cursor + 1 < n) {
        cursor += 2;
        continue;
      }
      if (input[cursor] == value_quote) {
        closed = true;
        break;
      }
      ++cursor;
    }
    if (closed) {
      out.append(input.substr(pos, value_start + 1 - pos));
      out += kMarker;
      out.push_back(value_quote);
      next = cursor + 1;
      return true;
    }
  }

  const bool colon_style = separator == ':';
  std::size_t value_end = value_start;
  while (value_end < n) {
    const char c = input[value_end];
    const bool stop = colon_style ? is_colon_value_delimiter(c) : is_value_delimiter(c);
    if (stop) {
      break;
    }
    ++value_end;
  }
  if (value_end == value_start) {
    return false;
  }
  out.append(input.substr(pos, value_start - pos));
  out += kMarker;
  next = value_end;
  return true;
}

}  // namespace

bool is_sensitive_key(std::string_view key) {
  const std::string normalized = normalize_key(key);
  constexpr std::string_view kEnvSuffix = "_env";
  if (normalized.size() > kEnvSuffix.size() &&
      normalized.compare(normalized.size() - kEnvSuffix.size(), kEnvSuffix.size(), kEnvSuffix) ==
          0) {
    return false;
  }
  static constexpr std::string_view kPatterns[] = {
      "password", "passwd",       "passphrase", "secret",      "token",
      "api_key",  "apikey",       "private_key", "access_key", "authorization",
      "credential", "cookie",     "master_key", "session_key", "signing_key",
      "encryption_key",
  };
  for (const std::string_view pattern : kPatterns) {
    if (normalized.find(pattern) != std::string::npos) {
      return true;
    }
  }
  return false;
}

std::string text(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  std::size_t i = 0;
  while (i < input.size()) {
    if (i + 3 <= input.size() && input[i] == ':' && input[i + 1] == '/' && input[i + 2] == '/') {
      i += redact_url_authority(input, i, out);
      continue;
    }

    if (starts_with_ci(input, i, "bot")) {
      const std::size_t consumed = match_telegram_bot_token(input, i);
      if (consumed > 0) {
        out += kMarker;
        i += consumed;
        continue;
      }
    }

    std::size_t next = i;
    if (try_redact_assignment(input, i, out, next)) {
      i = next;
      continue;
    }

    out.push_back(input[i]);
    ++i;
  }
  return out;
}

void json_in_place(nlohmann::json& value) {
  if (value.is_object()) {
    for (auto it = value.begin(); it != value.end(); ++it) {
      if (is_sensitive_key(it.key())) {
        it.value() = std::string(kMarker);
      } else {
        json_in_place(it.value());
      }
    }
  } else if (value.is_array()) {
    for (auto& item : value) {
      json_in_place(item);
    }
  } else if (value.is_string()) {
    const std::string& original = value.get_ref<const std::string&>();
    std::string redacted = text(original);
    if (redacted != original) {
      value = std::move(redacted);
    }
  }
}

nlohmann::json json_copy(const nlohmann::json& value) {
  nlohmann::json copy = value;
  json_in_place(copy);
  return copy;
}

}  // namespace sentinel::core::redact
