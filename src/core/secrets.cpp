#include "core/secrets.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cstdio>
#endif

#include "core/redact.hpp"

namespace sentinel::core {
namespace {

using nlohmann::json;

constexpr std::size_t kKeyBytes = crypto::AesGcmKey::kSize;

Result<std::vector<std::uint8_t>> decode_base64(std::string_view text) {
  const auto value_of = [](char ch) -> int {
    if (ch >= 'A' && ch <= 'Z') {
      return ch - 'A';
    }
    if (ch >= 'a' && ch <= 'z') {
      return ch - 'a' + 26;
    }
    if (ch >= '0' && ch <= '9') {
      return ch - '0' + 52;
    }
    if (ch == '+' || ch == '-') {
      return 62;
    }
    if (ch == '/' || ch == '_') {
      return 63;
    }
    return -1;
  };
  while (!text.empty() && (text.back() == '=' || text.back() == '\r' || text.back() == '\n')) {
    text.remove_suffix(1);
  }
  std::vector<std::uint8_t> out;
  out.reserve((text.size() * 3U) / 4U + 3U);
  std::uint32_t buffer = 0;
  int bits = 0;
  for (const char ch : text) {
    const int value = value_of(ch);
    if (value < 0) {
      return Result<std::vector<std::uint8_t>>::failure(
          ErrorCode::invalid_argument, "master key contains invalid base64 characters",
          "secrets");
    }
    buffer = (buffer << 6U) | static_cast<std::uint32_t>(value);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<std::uint8_t>((buffer >> static_cast<unsigned>(bits)) & 0xFFU));
    }
  }
  return out;
}

Result<std::array<std::uint8_t, kKeyBytes>> parse_master_key(std::string_view text) {
  while (!text.empty() &&
         (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' ||
          text.front() == '\n')) {
    text.remove_prefix(1);
  }
  while (!text.empty() &&
         (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' ||
          text.back() == '\n')) {
    text.remove_suffix(1);
  }
  std::array<std::uint8_t, kKeyBytes> key{};
  std::string hex(text);
  if (hex.size() == kKeyBytes * 2U && hex.rfind("0x", 0) != 0) {
    const auto decoded = crypto::from_hex(hex);
    if (decoded && decoded.value().size() == kKeyBytes) {
      std::copy(decoded.value().begin(), decoded.value().end(), key.begin());
      return key;
    }
  }
  if (text.size() >= 40U) {
    const auto decoded = decode_base64(text);
    if (decoded && decoded.value().size() == kKeyBytes) {
      std::copy(decoded.value().begin(), decoded.value().end(), key.begin());
      return key;
    }
  }
  return Result<std::array<std::uint8_t, kKeyBytes>>::failure(
      ErrorCode::invalid_argument, "master key must be 32 bytes encoded as 64 hex characters or base64",
      "secrets");
}

bool read_text_file(const std::filesystem::path& path, std::string& out) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    return false;
  }
  out.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
  return true;
}

Status write_text_atomic(const std::filesystem::path& final_path, std::string_view bytes,
                         bool owner_only) {
  std::error_code ec;
  const std::filesystem::path parent = final_path.parent_path();
  if (!parent.empty()) {
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      return Status::error(ErrorCode::io_error,
                           "cannot create directory '" + parent.string() + "': " + ec.message(),
                           "secrets");
    }
  }
  std::filesystem::path temp_path = final_path;
  temp_path += ".tmp";
  {
    std::ofstream stream(temp_path, std::ios::binary | std::ios::trunc);
    if (!stream) {
      return Status::error(ErrorCode::io_error,
                           "cannot open '" + temp_path.string() + "' for writing", "secrets");
    }
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    stream.flush();
    if (!stream.good()) {
      stream.close();
      std::filesystem::remove(temp_path, ec);
      return Status::error(ErrorCode::io_error, "cannot write '" + temp_path.string() + "'",
                           "secrets");
    }
  }
  if (owner_only) {
    std::filesystem::permissions(temp_path,
                                 std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace, ec);
    ec.clear();
  }
#ifdef _WIN32
  if (MoveFileExW(temp_path.wstring().c_str(), final_path.wstring().c_str(),
                  MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0) {
    std::filesystem::remove(temp_path, ec);
    return Status::error(ErrorCode::io_error, "cannot replace '" + final_path.string() + "'",
                         "secrets");
  }
#else
  if (std::rename(temp_path.string().c_str(), final_path.string().c_str()) != 0) {
    std::filesystem::remove(temp_path, ec);
    return Status::error(ErrorCode::io_error, "cannot replace '" + final_path.string() + "'",
                         "secrets");
  }
#endif
  return Status::success();
}

}  // namespace

Result<SecretStore> SecretStore::open(const std::filesystem::path& data_dir,
                                      const std::string& master_key_override) {
  const Status sodium = crypto::ensure_initialized();
  if (!sodium) {
    return sodium.error();
  }
  SecretStore store;
  store.file_path_ = data_dir / "secrets.enc";

  std::string key_text = master_key_override;
  if (key_text.empty()) {
    const std::filesystem::path key_file = data_dir / "secrets.key";
    if (!read_text_file(key_file, key_text)) {
      const auto generated = crypto::random_hex(kKeyBytes);
      if (!generated) {
        return generated.error();
      }
      key_text = generated.value();
      const Status written = write_text_atomic(key_file, key_text + "\n", /*owner_only=*/true);
      if (!written) {
        return written.error();
      }
    }
  }
  const auto key_bytes = parse_master_key(key_text);
  if (!key_bytes) {
    return key_bytes.error();
  }
  const auto key = crypto::AesGcmKey::from_bytes(key_bytes.value());
  if (!key) {
    return key.error();
  }
  store.key_ = key.value();

  std::string file_text;
  if (read_text_file(store.file_path_, file_text) && !file_text.empty()) {
    json document;
    try {
      document = json::parse(file_text);
    } catch (const std::exception&) {
      return Error{ErrorCode::parse_error, "secrets.enc is not valid JSON", "secrets"};
    }
    if (!document.is_object() || !document.contains("entries") ||
        !document.at("entries").is_object()) {
      return Error{ErrorCode::parse_error, "secrets.enc is missing its entries object", "secrets"};
    }
    for (const auto& [name, entry] : document.at("entries").items()) {
      if (!entry.is_object() || !entry.contains("nonce") || !entry.contains("ciphertext") ||
          !entry.at("nonce").is_string() || !entry.at("ciphertext").is_string()) {
        return Error{ErrorCode::parse_error, "secrets.enc entry '" + name + "' is malformed",
                     "secrets"};
      }
      const auto nonce_bytes = crypto::from_hex(entry.at("nonce").get<std::string>());
      const auto cipher_bytes = crypto::from_hex(entry.at("ciphertext").get<std::string>());
      if (!nonce_bytes || !cipher_bytes ||
          nonce_bytes.value().size() != crypto::AesGcmKey::kNonceSize) {
        return Error{ErrorCode::crypto_error, "secrets.enc entry '" + name + "' is corrupt",
                     "secrets"};
      }
      crypto::EncryptedData data;
      std::copy(nonce_bytes.value().begin(), nonce_bytes.value().end(), data.nonce.begin());
      data.ciphertext = cipher_bytes.value();
      const auto plaintext = crypto::aes256_gcm_decrypt(store.key_, data, {});
      if (!plaintext) {
        return Error{ErrorCode::crypto_error,
                     "cannot decrypt secrets.enc entry '" + name +
                         "' (wrong master key or corrupted file)",
                     "secrets"};
      }
      const auto& bytes = plaintext.value();
      store.values_[name] = std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }
  }
  return store;
}

Result<std::optional<std::string>> SecretStore::get(std::string_view name) const {
  std::lock_guard<std::mutex> lock(*mutex_);
  const auto it = values_.find(std::string(name));
  if (it == values_.end()) {
    return std::optional<std::string>{};
  }
  return std::optional<std::string>{it->second};
}

Status SecretStore::set(std::string_view name, std::string_view value) {
  if (name.empty()) {
    return Status::error(ErrorCode::invalid_argument, "secret name must not be empty", "secrets");
  }
  std::lock_guard<std::mutex> lock(*mutex_);
  const std::string key(name);
  const auto previous = values_.find(key);
  const std::optional<std::string> old_value =
      previous != values_.end() ? std::optional<std::string>(previous->second) : std::nullopt;
  values_[key] = std::string(value);
  const Status persisted = persist();
  if (!persisted) {
    if (old_value.has_value()) {
      values_[key] = *old_value;
    } else {
      values_.erase(key);
    }
    return persisted;
  }
  return Status::success();
}

Status SecretStore::erase(std::string_view name) {
  std::lock_guard<std::mutex> lock(*mutex_);
  const auto it = values_.find(std::string(name));
  if (it == values_.end()) {
    return Status::success();
  }
  const std::string old_value = it->second;
  values_.erase(it);
  const Status persisted = persist();
  if (!persisted) {
    values_[std::string(name)] = old_value;
    return persisted;
  }
  return Status::success();
}

Result<std::vector<std::string>> SecretStore::names() const {
  std::lock_guard<std::mutex> lock(*mutex_);
  std::vector<std::string> result;
  result.reserve(values_.size());
  for (const auto& [name, value] : values_) {
    static_cast<void>(value);
    result.push_back(name);
  }
  return result;
}

Status SecretStore::persist() const {
  json document;
  document["version"] = 1;
  json entries = json::object();
  for (const auto& [name, value] : values_) {
    const auto encrypted = crypto::aes256_gcm_encrypt(
        key_, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(value.data()),
                                            value.size()),
        {});
    if (!encrypted) {
      return Status::error(encrypted.error().code, encrypted.error().message,
                           encrypted.error().context);
    }
    entries[name] = json{{"nonce", crypto::to_hex(encrypted.value().nonce)},
                         {"ciphertext", crypto::to_hex(encrypted.value().ciphertext)}};
  }
  document["entries"] = std::move(entries);
  return write_text_atomic(file_path_, document.dump(2) + "\n", /*owner_only=*/true);
}

}  // namespace sentinel::core
