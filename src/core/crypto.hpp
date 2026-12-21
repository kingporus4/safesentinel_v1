#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/result.hpp"

namespace sentinel::core::crypto {

// Idempotent global initialization (libsodium sodium_init). Safe from any thread.
Status ensure_initialized();

// --- Random -----------------------------------------------------------------
Status fill_random(std::span<std::uint8_t> out);
Result<std::vector<std::uint8_t>> random_bytes(std::size_t count);
Result<std::string> random_hex(std::size_t num_bytes);

// --- Hex encoding -----------------------------------------------------------
std::string to_hex(std::span<const std::uint8_t> data);
Result<std::vector<std::uint8_t>> from_hex(std::string_view hex);

// --- Hashing / MAC ----------------------------------------------------------
std::string sha256_hex(std::span<const std::uint8_t> data);
std::string sha256_hex(std::string_view data);
std::string hmac_sha256_hex(std::span<const std::uint8_t> key,
                            std::span<const std::uint8_t> message);
std::string hmac_sha256_hex(std::string_view key, std::string_view message);

// Length-independent public size comparison; contents compared in constant time.
bool constant_time_equal(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b);

// --- Password hashing (Argon2id) -------------------------------------------
// Locked default (SYSTEM_ARCHITECTURE_AND_PLAN 11.2): 64 MiB, t=3, p=1.
struct Argon2idParams {
  std::uint64_t memory_bytes = 64ULL * 1024ULL * 1024ULL;
  std::uint32_t iterations = 3;
  std::uint32_t parallelism = 1;  // libsodium's high-level API always uses p=1
};

// Encodes as "$argon2id$v=19$m=<KiB>,t=<n>,p=1$<salt_b64>$<hash_b64>".
Result<std::string> hash_password(std::string_view password, const Argon2idParams& params = {});

// ok(true): password matches. ok(false): password does not match.
// Error: malformed encoded hash or unsupported parameters (e.g. absurd memory request).
Result<bool> verify_password(std::string_view password, std::string_view encoded_hash);

// Syntactic/parameter validity of an encoded hash without computing Argon2id.
bool is_valid_password_hash(std::string_view encoded_hash);

// --- AES-256-GCM (secrets at rest) ------------------------------------------
class AesGcmKey {
 public:
  static constexpr std::size_t kSize = 32;
  static constexpr std::size_t kNonceSize = 12;

  static Result<AesGcmKey> from_bytes(std::span<const std::uint8_t> bytes);
  static Result<AesGcmKey> from_hex(std::string_view hex);
  static AesGcmKey generate();

  // False on CPUs without AES acceleration; libsodium refuses software AES-GCM.
  static bool is_available() noexcept;

  std::span<const std::uint8_t, kSize> bytes() const noexcept { return key_; }

 private:
  std::array<std::uint8_t, kSize> key_{};
};

struct EncryptedData {
  std::array<std::uint8_t, AesGcmKey::kNonceSize> nonce{};
  // Ciphertext followed by the 16-byte GCM authentication tag.
  std::vector<std::uint8_t> ciphertext;
};

Result<EncryptedData> aes256_gcm_encrypt(const AesGcmKey& key,
                                         std::span<const std::uint8_t> plaintext,
                                         std::span<const std::uint8_t> aad = {});

Result<std::vector<std::uint8_t>> aes256_gcm_decrypt(const AesGcmKey& key,
                                                     const EncryptedData& data,
                                                     std::span<const std::uint8_t> aad = {});

}  // namespace sentinel::core::crypto
