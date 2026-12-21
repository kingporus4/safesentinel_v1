#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>

namespace sentinel::media::wire {

inline constexpr std::uint16_t kProtocolVersion = 1;
inline constexpr std::uint16_t kPixelFormatBgr24 = 1;
inline constexpr std::size_t kHeaderBytes = 48;
inline constexpr std::uint32_t kMaxDimension = 4096;
inline constexpr std::uint32_t kMaxPayloadBytes = 64u * 1024u * 1024u;
inline constexpr std::int64_t kUnknownPtsMs = std::numeric_limits<std::int64_t>::min();

struct FrameHeader {
  std::uint64_t seq = 0;
  std::int64_t pts_ms = kUnknownPtsMs;
  std::int64_t capture_mono_ms = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t payload_bytes = 0;
};

std::array<std::uint8_t, kHeaderBytes> encode_header(const FrameHeader& header);
bool decode_header(std::span<const std::uint8_t> bytes, FrameHeader& out, std::string& error);
bool validate_header(const FrameHeader& header, std::string& error);
bool expected_payload_bytes(std::uint32_t width, std::uint32_t height, std::uint32_t& out);

}  // namespace sentinel::media::wire
