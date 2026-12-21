#include "core/crypto.hpp"

#include <charconv>
#include <cstring>
#include <mutex>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <immintrin.h>
#include <intrin.h>
#endif

#include <sodium.h>

namespace sentinel::core::crypto {
namespace {

constexpr std::size_t kSha256Bytes = 32;
constexpr std::size_t kArgonSaltBytes = 16;
constexpr std::size_t kArgonDigestBytes = 32;
constexpr std::uint64_t kArgonMinMemoryBytes = 8ULL * 1024ULL;
constexpr std::uint64_t kArgonMaxMemoryBytes = 1024ULL * 1024ULL * 1024ULL;  // 1 GiB safety cap
constexpr std::uint32_t kArgonMaxIterations = 100;

constexpr std::uint8_t kDummyByte = 0;

const std::uint8_t* data_or_dummy(std::span<const std::uint8_t> bytes) {
  return bytes.empty() ? &kDummyByte : bytes.data();
}

const unsigned char* data_or_dummy(std::string_view text) {
  return text.empty() ? &kDummyByte : reinterpret_cast<const unsigned char*>(text.data());
}

std::string base64_encode(std::span<const std::uint8_t> bin) {
  const std::size_t max_len =
      sodium_base64_ENCODED_LEN(bin.size(), sodium_base64_VARIANT_ORIGINAL_NO_PADDING);
  std::string out(max_len, '\0');
  // sodium_bin2base64 returns a pointer to the NUL terminator inside out.
  const char* end = sodium_bin2base64(out.data(), out.size(), data_or_dummy(bin), bin.size(),
                                      sodium_base64_VARIANT_ORIGINAL_NO_PADDING);
  if (end == nullptr) {
    return {};
  }
  out.resize(std::strlen(out.data()));
  return out;
}

// libsodium's AES-256-GCM implementation uses AES-NI, PCLMUL and AVX instructions.
// Some prebuilt Windows libsodium archives are compiled without AVX runtime
// detection, making crypto_aead_aes256gcm_is_available() report false even on
// capable CPUs. Mirror the same CPU requirements here as a fallback.
bool cpu_supports_aesgcm() noexcept {
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#if defined(_MSC_VER)
  int regs[4] = {0, 0, 0, 0};
  __cpuidex(regs, 1, 0);
  constexpr unsigned int kPclmul = 1U << 1;
  constexpr unsigned int kAesNi = 1U << 25;
  constexpr unsigned int kOsxsave = 1U << 27;
  constexpr unsigned int kAvx = 1U << 28;
  constexpr unsigned int kRequired = kPclmul | kAesNi | kOsxsave | kAvx;
  const auto ecx = static_cast<unsigned int>(regs[2]);
  if ((ecx & kRequired) != kRequired) {
    return false;
  }
  constexpr unsigned long long kXcr0SseAndAvx = 0x6ULL;
  return (_xgetbv(0) & kXcr0SseAndAvx) == kXcr0SseAndAvx;
#else
  __builtin_cpu_init();
  return __builtin_cpu_supports("pclmul") != 0 && __builtin_cpu_supports("aes") != 0 &&
         __builtin_cpu_supports("avx") != 0;
#endif
#else
  return false;
#endif
}

Result<std::vector<std::uint8_t>> base64_decode_exact(std::string_view text, std::size_t expected) {
  std::vector<std::uint8_t> out(expected + 1);
  std::size_t decoded_len = 0;
  const char* end = nullptr;
  const int rc = sodium_base642bin(out.data(), out.size(), text.data(), text.size(), nullptr,
                                   &decoded_len, &end, sodium_base64_VARIANT_ORIGINAL_NO_PADDING);
  if (rc != 0 || end != text.data() + text.size() || decoded_len != expected) {
    return Result<std::vector<std::uint8_t>>::failure(ErrorCode::parse_error,
                                                      "invalid base64 field in password hash",
                                                      "argon2id");
  }
  out.resize(decoded_len);
  return out;
}

template <typename T>
bool parse_uint(std::string_view text, T& out) {
  if (text.empty()) {
    return false;
  }
  T value{};
  const char* begin = text.data();
  const char* end = text.data() + text.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc() || ptr != end) {
    return false;
  }
  out = value;
  return true;
}

struct ParsedPasswordHash {
  std::uint64_t memory_kib = 0;
  std::uint32_t iterations = 0;
  std::uint32_t parallelism = 0;
  std::vector<std::uint8_t> salt;
  std::vector<std::uint8_t> digest;
};

Result<std::vector<std::string_view>> split_dollars(std::string_view text) {
  std::vector<std::string_view> parts;
  if (text.empty() || text.front() != '$') {
    return Result<std::vector<std::string_view>>::failure(ErrorCode::parse_error,
                                                          "password hash must start with '$'",
                                                          "argon2id");
  }
  std::size_t start = 1;
  while (true) {
    const std::size_t pos = text.find('$', start);
    if (pos == std::string_view::npos) {
      parts.push_back(text.substr(start));
      break;
    }
    parts.push_back(text.substr(start, pos - start));
    start = pos + 1;
  }
  return parts;
}

Result<ParsedPasswordHash> parse_password_hash(std::string_view encoded) {
  auto parts_result = split_dollars(encoded);
  if (!parts_result.ok()) {
    return Result<ParsedPasswordHash>(parts_result.error());
  }
  const std::vector<std::string_view>& parts = parts_result.value();
  if (parts.size() != 5 || parts[0] != "argon2id" || parts[1] != "v=19") {
    return Result<ParsedPasswordHash>::failure(
        ErrorCode::parse_error, "unsupported or malformed argon2id hash header", "argon2id");
  }

  ParsedPasswordHash parsed;
  bool have_m = false;
  bool have_t = false;
  bool have_p = false;
  std::string_view params = parts[2];
  std::size_t start = 0;
  while (start <= params.size()) {
    const std::size_t comma = params.find(',', start);
    const std::string_view item =
        comma == std::string_view::npos ? params.substr(start) : params.substr(start, comma - start);
    if (item.size() < 3 || item[1] != '=') {
      return Result<ParsedPasswordHash>::failure(ErrorCode::parse_error,
                                                 "malformed argon2id parameter", "argon2id");
    }
    const std::string_view value = item.substr(2);
    const char key = item[0];
    if (key == 'm') {
      if (have_m || !parse_uint(value, parsed.memory_kib)) {
        return Result<ParsedPasswordHash>::failure(ErrorCode::parse_error,
                                                   "invalid argon2id memory parameter", "argon2id");
      }
      have_m = true;
    } else if (key == 't') {
      if (have_t || !parse_uint(value, parsed.iterations)) {
        return Result<ParsedPasswordHash>::failure(ErrorCode::parse_error,
                                                   "invalid argon2id iterations parameter",
                                                   "argon2id");
      }
      have_t = true;
    } else if (key == 'p') {
      if (have_p || !parse_uint(value, parsed.parallelism)) {
        return Result<ParsedPasswordHash>::failure(ErrorCode::parse_error,
                                                   "invalid argon2id parallelism parameter",
                                                   "argon2id");
      }
      have_p = true;
    } else {
      return Result<ParsedPasswordHash>::failure(ErrorCode::parse_error,
                                                 "unknown argon2id parameter", "argon2id");
    }
    if (comma == std::string_view::npos) {
      break;
    }
    start = comma + 1;
  }
  if (!have_m || !have_t || !have_p) {
    return Result<ParsedPasswordHash>::failure(ErrorCode::parse_error,
                                               "missing argon2id parameter", "argon2id");
  }
  if (parsed.parallelism != 1) {
    return Result<ParsedPasswordHash>::failure(ErrorCode::validation_error,
                                               "only argon2id parallelism=1 is supported",
                                               "argon2id");
  }
  if (parsed.memory_kib < kArgonMinMemoryBytes / 1024 ||
      parsed.memory_kib > kArgonMaxMemoryBytes / 1024) {
    return Result<ParsedPasswordHash>::failure(ErrorCode::validation_error,
                                               "argon2id memory parameter out of range",
                                               "argon2id");
  }
  if (parsed.iterations < 1 || parsed.iterations > kArgonMaxIterations) {
    return Result<ParsedPasswordHash>::failure(ErrorCode::validation_error,
                                               "argon2id iterations parameter out of range",
                                               "argon2id");
  }

  auto salt_result = base64_decode_exact(parts[3], kArgonSaltBytes);
  if (!salt_result.ok()) {
    return Result<ParsedPasswordHash>(salt_result.error());
  }
  auto digest_result = base64_decode_exact(parts[4], kArgonDigestBytes);
  if (!digest_result.ok()) {
    return Result<ParsedPasswordHash>(digest_result.error());
  }
  parsed.salt = std::move(salt_result).value();
  parsed.digest = std::move(digest_result).value();
  return parsed;
}

}  // namespace

Status ensure_initialized() {
  static std::once_flag once;
  static int init_result = -1;
  std::call_once(once, [] { init_result = sodium_init(); });
  if (init_result < 0) {
    return Status::error(ErrorCode::crypto_error, "libsodium initialization failed");
  }
  return Status::success();
}

Status fill_random(std::span<std::uint8_t> out) {
  const Status init = ensure_initialized();
  if (!init.ok()) {
    return init;
  }
  if (!out.empty()) {
    randombytes_buf(out.data(), out.size());
  }
  return Status::success();
}

Result<std::vector<std::uint8_t>> random_bytes(std::size_t count) {
  std::vector<std::uint8_t> out(count);
  const Status status = fill_random(out);
  if (!status.ok()) {
    return Result<std::vector<std::uint8_t>>(status.error());
  }
  return out;
}

Result<std::string> random_hex(std::size_t num_bytes) {
  auto bytes = random_bytes(num_bytes);
  if (!bytes.ok()) {
    return Result<std::string>(bytes.error());
  }
  return to_hex(bytes.value());
}

std::string to_hex(std::span<const std::uint8_t> data) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out;
  out.reserve(data.size() * 2);
  for (const std::uint8_t byte : data) {
    out.push_back(kDigits[byte >> 4U]);
    out.push_back(kDigits[byte & 0x0FU]);
  }
  return out;
}

Result<std::vector<std::uint8_t>> from_hex(std::string_view hex) {
  if (hex.size() % 2 != 0) {
    return Result<std::vector<std::uint8_t>>::failure(ErrorCode::parse_error,
                                                      "hex string has odd length", "hex");
  }
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') {
      return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
      return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
      return c - 'A' + 10;
    }
    return -1;
  };
  std::vector<std::uint8_t> out;
  out.reserve(hex.size() / 2);
  for (std::size_t i = 0; i < hex.size(); i += 2) {
    const int hi = nibble(hex[i]);
    const int lo = nibble(hex[i + 1]);
    if (hi < 0 || lo < 0) {
      return Result<std::vector<std::uint8_t>>::failure(ErrorCode::parse_error,
                                                        "invalid hex character", "hex");
    }
    out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
  }
  return out;
}

std::string sha256_hex(std::span<const std::uint8_t> data) {
  std::array<std::uint8_t, kSha256Bytes> digest{};
  crypto_hash_sha256(digest.data(), data_or_dummy(data),
                     static_cast<unsigned long long>(data.size()));
  return to_hex(digest);
}

std::string sha256_hex(std::string_view data) {
  return sha256_hex(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(data.data()),
                                                  data.size()));
}

std::string hmac_sha256_hex(std::span<const std::uint8_t> key,
                            std::span<const std::uint8_t> message) {
  crypto_auth_hmacsha256_state state;
  crypto_auth_hmacsha256_init(&state, data_or_dummy(key),
                              static_cast<unsigned long long>(key.size()));
  if (!message.empty()) {
    crypto_auth_hmacsha256_update(&state, message.data(),
                                  static_cast<unsigned long long>(message.size()));
  }
  std::array<std::uint8_t, crypto_auth_hmacsha256_BYTES> mac{};
  crypto_auth_hmacsha256_final(&state, mac.data());
  return to_hex(mac);
}

std::string hmac_sha256_hex(std::string_view key, std::string_view message) {
  return hmac_sha256_hex(
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(key.data()), key.size()),
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(message.data()),
                                    message.size()));
}

bool constant_time_equal(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b) {
  if (a.size() != b.size()) {
    return false;
  }
  if (a.empty()) {
    return true;
  }
  return sodium_memcmp(a.data(), b.data(), a.size()) == 0;
}

Result<std::string> hash_password(std::string_view password, const Argon2idParams& params) {
  if (params.parallelism != 1) {
    return Result<std::string>::failure(ErrorCode::invalid_argument,
                                        "only argon2id parallelism=1 is supported", "argon2id");
  }
  if (params.memory_bytes < kArgonMinMemoryBytes || params.memory_bytes > kArgonMaxMemoryBytes ||
      params.memory_bytes % 1024ULL != 0ULL) {
    return Result<std::string>::failure(ErrorCode::invalid_argument,
                                        "argon2id memory must be 8 KiB..1 GiB, multiple of 1 KiB",
                                        "argon2id");
  }
  if (params.iterations < 1 || params.iterations > kArgonMaxIterations) {
    return Result<std::string>::failure(ErrorCode::invalid_argument,
                                        "argon2id iterations must be 1..100", "argon2id");
  }
  const Status init = ensure_initialized();
  if (!init.ok()) {
    return Result<std::string>(init.error());
  }

  std::array<std::uint8_t, kArgonSaltBytes> salt{};
  randombytes_buf(salt.data(), salt.size());
  std::array<std::uint8_t, kArgonDigestBytes> digest{};
  const int rc = crypto_pwhash(digest.data(), digest.size(),
                               reinterpret_cast<const char*>(data_or_dummy(password)), password.size(),
                               salt.data(), params.iterations,
                               static_cast<std::size_t>(params.memory_bytes),
                               crypto_pwhash_ALG_ARGON2ID13);
  if (rc != 0) {
    return Result<std::string>::failure(ErrorCode::crypto_error,
                                        "argon2id hashing failed (out of memory?)", "argon2id");
  }

  std::string encoded = "$argon2id$v=19$m=";
  encoded += std::to_string(params.memory_bytes / 1024ULL);
  encoded += ",t=";
  encoded += std::to_string(params.iterations);
  encoded += ",p=1$";
  encoded += base64_encode(salt);
  encoded += '$';
  encoded += base64_encode(digest);
  return encoded;
}

Result<bool> verify_password(std::string_view password, std::string_view encoded_hash) {
  auto parsed_result = parse_password_hash(encoded_hash);
  if (!parsed_result.ok()) {
    return Result<bool>(parsed_result.error());
  }
  const ParsedPasswordHash& parsed = parsed_result.value();
  const Status init = ensure_initialized();
  if (!init.ok()) {
    return Result<bool>(init.error());
  }

  std::array<std::uint8_t, kArgonDigestBytes> derived{};
  const int rc = crypto_pwhash(derived.data(), derived.size(),
                               reinterpret_cast<const char*>(data_or_dummy(password)), password.size(),
                               parsed.salt.data(), parsed.iterations,
                               static_cast<std::size_t>(parsed.memory_kib * 1024ULL),
                               crypto_pwhash_ALG_ARGON2ID13);
  if (rc != 0) {
    return Result<bool>::failure(ErrorCode::crypto_error, "argon2id verification failed",
                                 "argon2id");
  }
  const bool match = sodium_memcmp(derived.data(), parsed.digest.data(), derived.size()) == 0;
  return match;
}

bool is_valid_password_hash(std::string_view encoded_hash) {
  return parse_password_hash(encoded_hash).ok();
}

Result<AesGcmKey> AesGcmKey::from_bytes(std::span<const std::uint8_t> bytes) {
  if (bytes.size() != kSize) {
    return Result<AesGcmKey>::failure(ErrorCode::invalid_argument,
                                      "AES-256-GCM key must be exactly 32 bytes", "aes256gcm");
  }
  AesGcmKey key;
  std::copy(bytes.begin(), bytes.end(), key.key_.begin());
  return key;
}

Result<AesGcmKey> AesGcmKey::from_hex(std::string_view hex) {
  auto bytes = crypto::from_hex(hex);
  if (!bytes.ok()) {
    return Result<AesGcmKey>(bytes.error());
  }
  return from_bytes(bytes.value());
}

AesGcmKey AesGcmKey::generate() {
  AesGcmKey key;
  randombytes_buf(key.key_.data(), key.key_.size());
  return key;
}

bool AesGcmKey::is_available() noexcept {
  static const bool available = [] {
    if (!ensure_initialized().ok()) {
      return false;
    }
    return crypto_aead_aes256gcm_is_available() != 0 || cpu_supports_aesgcm();
  }();
  return available;
}

Result<EncryptedData> aes256_gcm_encrypt(const AesGcmKey& key,
                                         std::span<const std::uint8_t> plaintext,
                                         std::span<const std::uint8_t> aad) {
  const Status init = ensure_initialized();
  if (!init.ok()) {
    return Result<EncryptedData>(init.error());
  }
  if (!AesGcmKey::is_available()) {
    return Result<EncryptedData>::failure(
        ErrorCode::not_implemented,
        "AES-256-GCM is unavailable on this CPU (no AES acceleration)", "aes256gcm");
  }

  EncryptedData out;
  randombytes_buf(out.nonce.data(), out.nonce.size());
  out.ciphertext.resize(plaintext.size() + crypto_aead_aes256gcm_ABYTES);

  unsigned long long ciphertext_len = 0;
  const int rc = crypto_aead_aes256gcm_encrypt(
      out.ciphertext.data(), &ciphertext_len, data_or_dummy(plaintext),
      static_cast<unsigned long long>(plaintext.size()), aad.empty() ? nullptr : aad.data(),
      static_cast<unsigned long long>(aad.size()), nullptr, out.nonce.data(), key.bytes().data());
  if (rc != 0) {
    return Result<EncryptedData>::failure(ErrorCode::crypto_error, "AES-256-GCM encryption failed",
                                          "aes256gcm");
  }
  out.ciphertext.resize(static_cast<std::size_t>(ciphertext_len));
  return out;
}

Result<std::vector<std::uint8_t>> aes256_gcm_decrypt(const AesGcmKey& key,
                                                     const EncryptedData& data,
                                                     std::span<const std::uint8_t> aad) {
  const Status init = ensure_initialized();
  if (!init.ok()) {
    return Result<std::vector<std::uint8_t>>(init.error());
  }
  if (!AesGcmKey::is_available()) {
    return Result<std::vector<std::uint8_t>>::failure(
        ErrorCode::not_implemented,
        "AES-256-GCM is unavailable on this CPU (no AES acceleration)", "aes256gcm");
  }
  if (data.ciphertext.size() < crypto_aead_aes256gcm_ABYTES) {
    return Result<std::vector<std::uint8_t>>::failure(ErrorCode::invalid_argument,
                                                      "ciphertext shorter than GCM tag",
                                                      "aes256gcm");
  }

  std::vector<std::uint8_t> plaintext(data.ciphertext.size() - crypto_aead_aes256gcm_ABYTES);
  unsigned long long plaintext_len = 0;
  std::uint8_t dummy = 0;
  std::uint8_t* output = plaintext.empty() ? &dummy : plaintext.data();
  const int rc = crypto_aead_aes256gcm_decrypt(
      output, &plaintext_len, nullptr, data.ciphertext.data(),
      static_cast<unsigned long long>(data.ciphertext.size()),
      aad.empty() ? nullptr : aad.data(), static_cast<unsigned long long>(aad.size()),
      data.nonce.data(), key.bytes().data());
  if (rc != 0) {
    return Result<std::vector<std::uint8_t>>::failure(
        ErrorCode::crypto_error, "AES-256-GCM authentication failed", "aes256gcm");
  }
  plaintext.resize(static_cast<std::size_t>(plaintext_len));
  return plaintext;
}

}  // namespace sentinel::core::crypto
