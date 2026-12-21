#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "core/result.hpp"
#include "core/time.hpp"

namespace sentinel::core {

// ULID (128-bit, lexicographically sortable): 48-bit Unix-ms timestamp + 80-bit
// randomness, Crockford Base32 encoded to 26 characters. Used for event IDs
// ("evt_" + ULID, Section 7.3).
class Ulid {
 public:
  static constexpr std::size_t kEncodedSize = 26;
  static constexpr std::size_t kRandomBytes = 10;
  static constexpr UtcMs kMaxTimestampMs = (1LL << 48) - 1;

  // Thread-safe. Within the same millisecond (or if the wall clock steps back)
  // the 80-bit random component is incremented for strict monotonicity.
  static Ulid generate();

  // Deterministic construction. timestamp_ms must be in [0, kMaxTimestampMs].
  static Ulid from_parts(UtcMs timestamp_ms, std::span<const std::uint8_t, kRandomBytes> randomness);

  // Accepts canonical uppercase or lowercase Crockford Base32 (no I, L, O, U).
  static Result<Ulid> parse(std::string_view text);

  std::string to_string() const;
  UtcMs timestamp_ms() const noexcept;
  const std::array<std::uint8_t, 16>& bytes() const noexcept { return bytes_; }

  friend bool operator==(const Ulid&, const Ulid&) = default;
  friend auto operator<=>(const Ulid&, const Ulid&) = default;

 private:
  explicit Ulid(const std::array<std::uint8_t, 16>& bytes) : bytes_(bytes) {}
  std::array<std::uint8_t, 16> bytes_{};
};

bool is_valid_ulid(std::string_view text);

// "evt_" + ULID, format used by the event store, snapshots, clips, and API.
std::string new_event_id();

// Validates `<prefix>_<ULID>` and returns the validated id on success.
Result<std::string> validate_prefixed_ulid(std::string_view id, std::string_view prefix);

}  // namespace sentinel::core
