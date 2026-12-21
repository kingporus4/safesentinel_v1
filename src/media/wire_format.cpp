#include "media/wire_format.hpp"

#include <cstring>
#include <utility>

namespace sentinel::media::wire {
namespace {

constexpr std::array<std::uint8_t, 4> kMagic{'S', 'S', 'F', 'R'};
constexpr std::size_t kOffMagic = 0;
constexpr std::size_t kOffVersion = 4;
constexpr std::size_t kOffPixelFormat = 6;
constexpr std::size_t kOffSeq = 8;
constexpr std::size_t kOffPts = 16;
constexpr std::size_t kOffCaptureMono = 24;
constexpr std::size_t kOffWidth = 32;
constexpr std::size_t kOffHeight = 36;
constexpr std::size_t kOffPayload = 40;
constexpr std::size_t kOffReserved = 44;

void put_u16(std::uint8_t* out, std::uint16_t value) {
  out[0] = static_cast<std::uint8_t>(value & 0xffu);
  out[1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
}

void put_u32(std::uint8_t* out, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    out[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu);
  }
}

void put_u64(std::uint8_t* out, std::uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    out[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu);
  }
}

std::uint16_t get_u16(const std::uint8_t* in) {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(in[0]) |
                                    (static_cast<std::uint16_t>(in[1]) << 8));
}

std::uint32_t get_u32(const std::uint8_t* in) {
  std::uint32_t value = 0;
  for (int i = 0; i < 4; ++i) {
    value |= static_cast<std::uint32_t>(in[i]) << (8 * i);
  }
  return value;
}

std::uint64_t get_u64(const std::uint8_t* in) {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(in[i]) << (8 * i);
  }
  return value;
}

}  // namespace

bool expected_payload_bytes(std::uint32_t width, std::uint32_t height, std::uint32_t& out) {
  if (width == 0 || height == 0 || width > kMaxDimension || height > kMaxDimension) {
    return false;
  }
  const std::uint64_t bytes =
      static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 3u;
  if (bytes > kMaxPayloadBytes) {
    return false;
  }
  out = static_cast<std::uint32_t>(bytes);
  return true;
}

bool validate_header(const FrameHeader& header, std::string& error) {
  if (header.width == 0 || header.height == 0) {
    error = "frame dimensions must be non-zero";
    return false;
  }
  if (header.width > kMaxDimension || header.height > kMaxDimension) {
    error = "frame dimensions exceed protocol limit";
    return false;
  }
  std::uint32_t expected = 0;
  if (!expected_payload_bytes(header.width, header.height, expected)) {
    error = "frame payload exceeds protocol limit";
    return false;
  }
  if (header.payload_bytes != expected) {
    error = "frame payload length does not match dimensions";
    return false;
  }
  return true;
}

std::array<std::uint8_t, kHeaderBytes> encode_header(const FrameHeader& header) {
  std::array<std::uint8_t, kHeaderBytes> bytes{};
  std::memcpy(bytes.data() + kOffMagic, kMagic.data(), kMagic.size());
  put_u16(bytes.data() + kOffVersion, kProtocolVersion);
  put_u16(bytes.data() + kOffPixelFormat, kPixelFormatBgr24);
  put_u64(bytes.data() + kOffSeq, header.seq);
  put_u64(bytes.data() + kOffPts, static_cast<std::uint64_t>(header.pts_ms));
  put_u64(bytes.data() + kOffCaptureMono, static_cast<std::uint64_t>(header.capture_mono_ms));
  put_u32(bytes.data() + kOffWidth, header.width);
  put_u32(bytes.data() + kOffHeight, header.height);
  put_u32(bytes.data() + kOffPayload, header.payload_bytes);
  put_u32(bytes.data() + kOffReserved, 0);
  return bytes;
}

bool decode_header(std::span<const std::uint8_t> bytes, FrameHeader& out, std::string& error) {
  if (bytes.size() < kHeaderBytes) {
    error = "truncated frame header";
    return false;
  }
  if (std::memcmp(bytes.data() + kOffMagic, kMagic.data(), kMagic.size()) != 0) {
    error = "invalid frame magic";
    return false;
  }
  const std::uint16_t version = get_u16(bytes.data() + kOffVersion);
  if (version != kProtocolVersion) {
    error = "unsupported frame protocol version";
    return false;
  }
  const std::uint16_t pixel_format = get_u16(bytes.data() + kOffPixelFormat);
  if (pixel_format != kPixelFormatBgr24) {
    error = "unsupported frame pixel format";
    return false;
  }
  if (get_u32(bytes.data() + kOffReserved) != 0) {
    error = "non-zero reserved frame header field";
    return false;
  }

  FrameHeader parsed;
  parsed.seq = get_u64(bytes.data() + kOffSeq);
  parsed.pts_ms = static_cast<std::int64_t>(get_u64(bytes.data() + kOffPts));
  parsed.capture_mono_ms =
      static_cast<std::int64_t>(get_u64(bytes.data() + kOffCaptureMono));
  parsed.width = get_u32(bytes.data() + kOffWidth);
  parsed.height = get_u32(bytes.data() + kOffHeight);
  parsed.payload_bytes = get_u32(bytes.data() + kOffPayload);

  if (!validate_header(parsed, error)) {
    return false;
  }
  out = parsed;
  return true;
}

}  // namespace sentinel::media::wire
