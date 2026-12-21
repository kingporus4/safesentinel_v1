#include "media/wire_format.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>

namespace {

using sentinel::media::wire::FrameHeader;
using sentinel::media::wire::kHeaderBytes;
using sentinel::media::wire::kMaxDimension;
using sentinel::media::wire::kMaxPayloadBytes;
using sentinel::media::wire::kUnknownPtsMs;

TEST(WireFormatTest, RoundTripsHeaderFields) {
  FrameHeader header;
  header.seq = 42;
  header.pts_ms = 123456;
  header.capture_mono_ms = 9876543210LL;
  header.width = 640;
  header.height = 360;
  header.payload_bytes = 640u * 360u * 3u;

  const auto bytes = sentinel::media::wire::encode_header(header);
  FrameHeader decoded;
  std::string error;
  ASSERT_TRUE(sentinel::media::wire::decode_header(bytes, decoded, error)) << error;
  EXPECT_EQ(decoded.seq, header.seq);
  EXPECT_EQ(decoded.pts_ms, header.pts_ms);
  EXPECT_EQ(decoded.capture_mono_ms, header.capture_mono_ms);
  EXPECT_EQ(decoded.width, header.width);
  EXPECT_EQ(decoded.height, header.height);
  EXPECT_EQ(decoded.payload_bytes, header.payload_bytes);
}

TEST(WireFormatTest, UsesDocumentedLittleEndianLayout) {
  FrameHeader header;
  header.seq = 0x0102030405060708ULL;
  header.pts_ms = 0x1122334455667788LL;
  header.capture_mono_ms = 5;
  header.width = 0x0A0B0C0D;
  header.height = 0x01020304;
  header.payload_bytes = 0x00ABCDEF;
  const auto bytes = sentinel::media::wire::encode_header(header);

  EXPECT_EQ(bytes[0], 'S');
  EXPECT_EQ(bytes[1], 'S');
  EXPECT_EQ(bytes[2], 'F');
  EXPECT_EQ(bytes[3], 'R');
  EXPECT_EQ(bytes[4], 1);
  EXPECT_EQ(bytes[5], 0);
  EXPECT_EQ(bytes[6], 1);
  EXPECT_EQ(bytes[7], 0);
  EXPECT_EQ(bytes[8], 0x08);
  EXPECT_EQ(bytes[9], 0x07);
  EXPECT_EQ(bytes[15], 0x01);
  EXPECT_EQ(bytes[16], 0x88);
  EXPECT_EQ(bytes[23], 0x11);
  EXPECT_EQ(bytes[32], 0x0D);
  EXPECT_EQ(bytes[33], 0x0C);
  EXPECT_EQ(bytes[36], 0x04);
  EXPECT_EQ(bytes[40], 0xEF);
  EXPECT_EQ(bytes[47], 0);
}

TEST(WireFormatTest, RoundTripsUnknownPts) {
  FrameHeader header;
  header.seq = 1;
  header.pts_ms = kUnknownPtsMs;
  header.width = 16;
  header.height = 16;
  header.payload_bytes = 16u * 16u * 3u;
  const auto bytes = sentinel::media::wire::encode_header(header);
  FrameHeader decoded;
  std::string error;
  ASSERT_TRUE(sentinel::media::wire::decode_header(bytes, decoded, error)) << error;
  EXPECT_EQ(decoded.pts_ms, kUnknownPtsMs);
}

TEST(WireFormatTest, RejectsTruncatedOrCorruptHeaders) {
  FrameHeader header;
  header.width = 16;
  header.height = 16;
  header.payload_bytes = 16u * 16u * 3u;
  const auto encoded = sentinel::media::wire::encode_header(header);
  FrameHeader decoded;
  std::string error;

  std::array<std::uint8_t, kHeaderBytes - 1> short_bytes{};
  std::copy_n(encoded.begin(), short_bytes.size(), short_bytes.begin());
  EXPECT_FALSE(sentinel::media::wire::decode_header(short_bytes, decoded, error));
  EXPECT_FALSE(error.empty());

  auto corrupt = encoded;
  corrupt[0] = 'X';
  EXPECT_FALSE(sentinel::media::wire::decode_header(corrupt, decoded, error));
  EXPECT_NE(error.find("magic"), std::string::npos);

  corrupt = encoded;
  corrupt[4] = 2;
  EXPECT_FALSE(sentinel::media::wire::decode_header(corrupt, decoded, error));

  corrupt = encoded;
  corrupt[6] = 2;
  EXPECT_FALSE(sentinel::media::wire::decode_header(corrupt, decoded, error));

  corrupt = encoded;
  corrupt[47] = 1;
  EXPECT_FALSE(sentinel::media::wire::decode_header(corrupt, decoded, error));
}

TEST(WireFormatTest, ValidatesDimensionsAndPayloadSize) {
  FrameHeader header;
  header.width = 16;
  header.height = 16;
  header.payload_bytes = 16u * 16u * 3u;
  std::string error;
  EXPECT_TRUE(sentinel::media::wire::validate_header(header, error));

  header.width = 0;
  EXPECT_FALSE(sentinel::media::wire::validate_header(header, error));

  header.width = 16;
  header.payload_bytes -= 1;
  EXPECT_FALSE(sentinel::media::wire::validate_header(header, error));

  header.payload_bytes = 16u * 16u * 3u;
  header.width = kMaxDimension + 1;
  EXPECT_FALSE(sentinel::media::wire::validate_header(header, error));
}

TEST(WireFormatTest, ExpectedPayloadBytesChecksLimits) {
  std::uint32_t bytes = 0;
  EXPECT_TRUE(sentinel::media::wire::expected_payload_bytes(640, 360, bytes));
  EXPECT_EQ(bytes, 640u * 360u * 3u);

  EXPECT_FALSE(sentinel::media::wire::expected_payload_bytes(0, 360, bytes));
  EXPECT_FALSE(sentinel::media::wire::expected_payload_bytes(640, 0, bytes));
  EXPECT_FALSE(sentinel::media::wire::expected_payload_bytes(
      std::numeric_limits<std::uint32_t>::max(), std::numeric_limits<std::uint32_t>::max(),
      bytes));
  EXPECT_LE(static_cast<std::uint64_t>(kMaxDimension) * kMaxDimension * 3u,
            static_cast<std::uint64_t>(kMaxPayloadBytes));
}

}  // namespace
