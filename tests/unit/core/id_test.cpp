#include "core/id.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <set>
#include <string>

namespace sentinel::core {
namespace {

std::array<std::uint8_t, Ulid::kRandomBytes> random_with_last(std::uint8_t value) {
  std::array<std::uint8_t, Ulid::kRandomBytes> bytes{};
  bytes.back() = value;
  return bytes;
}

TEST(UlidTest, EncodesKnownPatterns) {
  // Zero timestamp + zero randomness is all zeroes.
  const auto zeros = random_with_last(0);
  EXPECT_EQ(Ulid::from_parts(0, zeros).to_string(), "00000000000000000000000000");

  // 48-bit timestamp 1 sits in the last timestamp character.
  EXPECT_EQ(Ulid::from_parts(1, zeros).to_string(), "00000000010000000000000000");
  // 5-bit value 31 ('Z') at the end of the timestamp; 32 carries to previous char.
  EXPECT_EQ(Ulid::from_parts(31, zeros).to_string(), "000000000Z0000000000000000");
  EXPECT_EQ(Ulid::from_parts(32, zeros).to_string(), "00000000100000000000000000");
  // Maximum 48-bit timestamp encodes as 7 followed by nine Z characters.
  EXPECT_EQ(Ulid::from_parts(Ulid::kMaxTimestampMs, zeros).to_string(),
            "7ZZZZZZZZZ0000000000000000");

  // The random component encodes as big-endian base32.
  EXPECT_EQ(Ulid::from_parts(0, random_with_last(1)).to_string(), "0000000000000000000000000" "1");
  EXPECT_EQ(Ulid::from_parts(0, random_with_last(31)).to_string(), "0000000000000000000000000Z");
  EXPECT_EQ(Ulid::from_parts(0, random_with_last(32)).to_string(), "00000000000000000000000010");
  auto top_bit = random_with_last(0);
  top_bit.front() = 0x80;
  EXPECT_EQ(Ulid::from_parts(0, top_bit).to_string().substr(10, 2), "G0");
}

TEST(UlidTest, ParseRoundTripsAndExtractsTimestamp) {
  std::array<std::uint8_t, Ulid::kRandomBytes> randomness{};
  for (std::size_t i = 0; i < randomness.size(); ++i) {
    randomness[i] = static_cast<std::uint8_t>(0xA0 + i);
  }
  const UtcMs timestamp = 1'797'000'000'123LL;
  const Ulid original = Ulid::from_parts(timestamp, randomness);
  const std::string text = original.to_string();
  ASSERT_EQ(text.size(), Ulid::kEncodedSize);
  EXPECT_TRUE(is_valid_ulid(text));

  auto parsed = Ulid::parse(text);
  ASSERT_TRUE(parsed.ok());
  EXPECT_EQ(parsed.value(), original);
  EXPECT_EQ(parsed.value().timestamp_ms(), timestamp);
  EXPECT_EQ(parsed.value().to_string(), text);

  // Lowercase input is accepted and equals the canonical uppercase form.
  std::string lower = text;
  for (char& c : lower) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  auto parsed_lower = Ulid::parse(lower);
  ASSERT_TRUE(parsed_lower.ok());
  EXPECT_EQ(parsed_lower.value(), original);
}

TEST(UlidTest, ParsesZeroAndMaxVectors) {
  auto zero = Ulid::parse("00000000000000000000000000");
  ASSERT_TRUE(zero.ok());
  EXPECT_EQ(zero.value().timestamp_ms(), 0);

  auto max_ts = Ulid::parse("7ZZZZZZZZZ0000000000000000");
  ASSERT_TRUE(max_ts.ok());
  EXPECT_EQ(max_ts.value().timestamp_ms(), Ulid::kMaxTimestampMs);
}

TEST(UlidTest, RejectsInvalidText) {
  EXPECT_FALSE(Ulid::parse("").ok());
  EXPECT_FALSE(Ulid::parse("0000000000000000000000000").ok());   // 25 chars
  EXPECT_FALSE(Ulid::parse("000000000000000000000000000").ok()); // 27 chars
  EXPECT_FALSE(Ulid::parse("0000000000000000000000000I").ok());  // excluded letter I
  EXPECT_FALSE(Ulid::parse("0000000000000000000000000L").ok());  // excluded letter L
  EXPECT_FALSE(Ulid::parse("0000000000000000000000000O").ok());  // excluded letter O
  EXPECT_FALSE(Ulid::parse("0000000000000000000000000U").ok());  // excluded letter U
  EXPECT_FALSE(Ulid::parse("0000000000000000000000000!").ok());
  EXPECT_FALSE(Ulid::parse("80000000000000000000000000").ok());  // timestamp overflow
  EXPECT_FALSE(Ulid::parse("ZZZZZZZZZZ0000000000000000").ok());  // timestamp overflow
}

TEST(UlidTest, OrderingFollowsTimestampThenRandomness) {
  const auto zeros = random_with_last(0);
  auto low = random_with_last(5);
  const Ulid a = Ulid::from_parts(1000, zeros);
  const Ulid b = Ulid::from_parts(1000, low);
  const Ulid c = Ulid::from_parts(1001, zeros);
  EXPECT_LT(a, b);
  EXPECT_LT(b, c);
  EXPECT_LT(a, c);
  EXPECT_TRUE(a.to_string() < b.to_string());
  EXPECT_TRUE(b.to_string() < c.to_string());
}

TEST(UlidTest, GenerateIsUniqueMonotonicAndTimestamped) {
  const UtcMs before = utc_now_ms();
  std::set<std::string> seen;
  Ulid previous{Ulid::from_parts(0, random_with_last(0))};
  constexpr int kCount = 2000;
  for (int i = 0; i < kCount; ++i) {
    const Ulid id = Ulid::generate();
    const std::string text = id.to_string();
    ASSERT_EQ(text.size(), Ulid::kEncodedSize);
    ASSERT_TRUE(seen.insert(text).second) << "duplicate ULID " << text;
    if (i > 0) {
      // ULID spec: monotonic within the same millisecond.
      EXPECT_LT(previous, id);
      EXPECT_GE(id.timestamp_ms(), previous.timestamp_ms());
    }
    EXPECT_GE(id.timestamp_ms(), before);
    EXPECT_LE(id.timestamp_ms(), utc_now_ms() + 1000);
    ASSERT_TRUE(is_valid_ulid(text));
    previous = id;
  }
}

TEST(UlidTest, EventIdsCarryPrefixAndValidate) {
  const std::string event_id = new_event_id();
  EXPECT_EQ(event_id.rfind("evt_", 0), 0U);
  EXPECT_EQ(event_id.size(), 4U + Ulid::kEncodedSize);

  auto validated = validate_prefixed_ulid(event_id, "evt");
  ASSERT_TRUE(validated.ok());
  EXPECT_EQ(validated.value(), event_id);

  EXPECT_FALSE(validate_prefixed_ulid(event_id, "cam").ok());
  EXPECT_FALSE(validate_prefixed_ulid("evt_" + event_id, "evt").ok());
  EXPECT_FALSE(validate_prefixed_ulid("evt_short", "evt").ok());
  EXPECT_FALSE(validate_prefixed_ulid(event_id.substr(4), "evt").ok());
  EXPECT_FALSE(validate_prefixed_ulid("evtX" + event_id.substr(3), "evt").ok());
  EXPECT_FALSE(validate_prefixed_ulid(event_id, "").ok());
}

}  // namespace
}  // namespace sentinel::core
