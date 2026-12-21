#include "core/id.hpp"

#include <mutex>

#include "core/crypto.hpp"

namespace sentinel::core {
namespace {

constexpr std::string_view kCrockfordAlphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

char encode_digit(std::uint32_t value) {
  return kCrockfordAlphabet[value & 0x1FU];
}

int decode_digit(char c) {
  // Crockford decoding is case-insensitive.
  if (c >= 'a' && c <= 'z') {
    c = static_cast<char>(c - 'a' + 'A');
  }
  for (std::size_t i = 0; i < kCrockfordAlphabet.size(); ++i) {
    if (kCrockfordAlphabet[i] == c) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

std::string encode_ulid(const std::array<std::uint8_t, 16>& bytes) {
  std::string out(Ulid::kEncodedSize, '\0');

  // 48-bit timestamp -> 10 characters (most significant first).
  std::uint64_t timestamp = 0;
  for (std::size_t i = 0; i < 6; ++i) {
    timestamp = (timestamp << 8U) | bytes[i];
  }
  for (std::size_t i = 0; i < 10; ++i) {
    const std::size_t shift = (9 - i) * 5;
    out[i] = encode_digit(static_cast<std::uint32_t>((timestamp >> shift) & 0x1FU));
  }

  // 80-bit random component -> 16 characters, big-endian bitstream.
  for (std::size_t j = 0; j < 16; ++j) {
    const std::size_t bit_pos = j * 5;
    const std::size_t byte_index = bit_pos / 8;
    const std::size_t shift = bit_pos % 8;
    const std::uint32_t b0 = bytes[6 + byte_index];
    const std::uint32_t b1 = (byte_index + 1 < Ulid::kRandomBytes) ? bytes[6 + byte_index + 1] : 0U;
    const std::uint32_t b2 = (byte_index + 2 < Ulid::kRandomBytes) ? bytes[6 + byte_index + 2] : 0U;
    const std::uint32_t acc = (b0 << 16U) | (b1 << 8U) | b2;
    const std::uint32_t digit = (acc >> (19U - static_cast<std::uint32_t>(shift))) & 0x1FU;
    out[10 + j] = encode_digit(digit);
  }
  return out;
}

bool increment_random(std::array<std::uint8_t, Ulid::kRandomBytes>& random) {
  for (std::size_t i = random.size(); i-- > 0;) {
    random[i] = static_cast<std::uint8_t>(random[i] + 1U);
    if (random[i] != 0) {
      return true;
    }
  }
  return false;  // 80-bit overflow
}

}  // namespace

Ulid Ulid::from_parts(UtcMs timestamp_ms, std::span<const std::uint8_t, kRandomBytes> randomness) {
  std::array<std::uint8_t, 16> bytes{};
  const std::uint64_t ts = static_cast<std::uint64_t>(timestamp_ms);
  for (std::size_t i = 0; i < 6; ++i) {
    bytes[i] = static_cast<std::uint8_t>((ts >> ((5 - i) * 8)) & 0xFFU);
  }
  for (std::size_t i = 0; i < kRandomBytes; ++i) {
    bytes[6 + i] = randomness[i];
  }
  return Ulid(bytes);
}

Ulid Ulid::generate() {
  static std::mutex mutex;
  static UtcMs last_ms = -1;
  static std::array<std::uint8_t, kRandomBytes> last_random{};

  const Status init = crypto::ensure_initialized();
  (void)init;

  std::lock_guard<std::mutex> lock(mutex);
  const UtcMs now = utc_now_ms();
  if (now > last_ms && now <= kMaxTimestampMs) {
    last_ms = now;
    (void)crypto::fill_random(last_random);
  } else {
    if (!increment_random(last_random)) {
      // 2^80 IDs within one millisecond: advance to the next millisecond.
      if (last_ms < kMaxTimestampMs) {
        ++last_ms;
      }
      (void)crypto::fill_random(last_random);
    }
  }
  return from_parts(last_ms, last_random);
}

Result<Ulid> Ulid::parse(std::string_view text) {
  if (text.size() != kEncodedSize) {
    return Result<Ulid>::failure(ErrorCode::parse_error, "ULID must be 26 characters", "ulid");
  }

  std::array<std::uint8_t, 16> bytes{};

  // First 10 characters: 48-bit timestamp in 50 bits (top 2 bits must be zero).
  std::uint64_t timestamp = 0;
  for (std::size_t i = 0; i < 10; ++i) {
    const int digit = decode_digit(text[i]);
    if (digit < 0) {
      return Result<Ulid>::failure(ErrorCode::parse_error, "invalid Crockford Base32 character",
                                   "ulid");
    }
    if (i == 0 && digit > 7) {
      return Result<Ulid>::failure(ErrorCode::parse_error, "ULID timestamp overflow", "ulid");
    }
    timestamp = (timestamp << 5U) | static_cast<std::uint64_t>(digit);
  }
  for (std::size_t i = 0; i < 6; ++i) {
    bytes[i] = static_cast<std::uint8_t>((timestamp >> ((5 - i) * 8)) & 0xFFU);
  }

  // Last 16 characters: 80-bit random component.
  std::uint32_t acc = 0;
  unsigned bits = 0;
  std::size_t out_index = 0;
  for (std::size_t i = 10; i < 16 + 10; ++i) {
    const int digit = decode_digit(text[i]);
    if (digit < 0) {
      return Result<Ulid>::failure(ErrorCode::parse_error, "invalid Crockford Base32 character",
                                   "ulid");
    }
    acc = (acc << 5U) | static_cast<std::uint32_t>(digit);
    bits += 5;
    if (bits >= 8) {
      bits -= 8;
      bytes[6 + out_index] = static_cast<std::uint8_t>((acc >> bits) & 0xFFU);
      ++out_index;
      acc = bits == 0 ? 0U : (acc & ((1U << bits) - 1U));
    }
  }
  return Ulid(bytes);
}

std::string Ulid::to_string() const { return encode_ulid(bytes_); }

UtcMs Ulid::timestamp_ms() const noexcept {
  std::uint64_t ts = 0;
  for (std::size_t i = 0; i < 6; ++i) {
    ts = (ts << 8U) | bytes_[i];
  }
  return static_cast<UtcMs>(ts);
}

bool is_valid_ulid(std::string_view text) { return Ulid::parse(text).ok(); }

std::string new_event_id() { return "evt_" + Ulid::generate().to_string(); }

Result<std::string> validate_prefixed_ulid(std::string_view id, std::string_view prefix) {
  if (prefix.empty()) {
    return Result<std::string>::failure(ErrorCode::invalid_argument, "empty id prefix", "id");
  }
  if (id.size() != prefix.size() + 1 + Ulid::kEncodedSize) {
    return Result<std::string>::failure(ErrorCode::parse_error, "id has wrong length", "id");
  }
  if (id.substr(0, prefix.size()) != prefix || id[prefix.size()] != '_') {
    return Result<std::string>::failure(ErrorCode::parse_error, "id has wrong prefix", "id");
  }
  auto parsed = Ulid::parse(id.substr(prefix.size() + 1));
  if (!parsed.ok()) {
    return Result<std::string>(parsed.error());
  }
  return std::string(id);
}

}  // namespace sentinel::core
