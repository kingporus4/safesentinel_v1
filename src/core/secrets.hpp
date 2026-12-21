#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/crypto.hpp"
#include "core/result.hpp"

namespace sentinel::core {

// Encrypted secret store (Section 11.4): secrets.enc holds a JSON map of
// secret name -> value encrypted with AES-256-GCM (one nonce per secret) using
// a 32-byte master key from SENTINEL_MASTER_KEY (64 hex chars or base64) or a
// secrets.key file (hex, 0600 best effort) generated on first use.
//
// Lookup order for referenced environment names is: process environment >
// encrypted secrets.enc (Runtime wires SecretStore into its env lookup).
class SecretStore {
 public:
  static Result<SecretStore> open(const std::filesystem::path& data_dir,
                                  const std::string& master_key_override = {});

  Result<std::optional<std::string>> get(std::string_view name) const;
  Status set(std::string_view name, std::string_view value);
  Status erase(std::string_view name);
  Result<std::vector<std::string>> names() const;

  [[nodiscard]] const std::filesystem::path& file_path() const noexcept { return file_path_; }

 private:
  SecretStore() = default;

  Status persist() const;

  mutable std::unique_ptr<std::mutex> mutex_ = std::make_unique<std::mutex>();
  std::filesystem::path file_path_;
  crypto::AesGcmKey key_{};
  std::map<std::string, std::string> values_;
};

}  // namespace sentinel::core
