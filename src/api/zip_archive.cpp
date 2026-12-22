#include "api/zip_archive.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace sentinel::api {
namespace {

constexpr std::uint32_t kLocalHeaderSignature = 0x04034b50U;
constexpr std::uint32_t kCentralHeaderSignature = 0x02014b50U;
constexpr std::uint32_t kEndOfCentralDirectorySignature = 0x06054b50U;
// 2026-01-01 00:00:00 in DOS format (date: ((year-1980)<<9)|(month<<5)|day).
constexpr std::uint16_t kDosTime = 0;
constexpr std::uint16_t kDosDate =
    static_cast<std::uint16_t>(((2026 - 1980) << 9) | (1 << 5) | 1);

std::uint32_t crc32(std::string_view data) {
  static const std::array<std::uint32_t, 256> kTable = [] {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256; ++i) {
      std::uint32_t value = i;
      for (int bit = 0; bit < 8; ++bit) {
        value = (value & 1U) != 0U ? (0xEDB88320U ^ (value >> 1U)) : (value >> 1U);
      }
      table[i] = value;
    }
    return table;
  }();
  std::uint32_t crc = 0xFFFFFFFFU;
  for (const char ch : data) {
    crc = kTable[(crc ^ static_cast<unsigned char>(ch)) & 0xFFU] ^ (crc >> 8U);
  }
  return crc ^ 0xFFFFFFFFU;
}

void append_u16(std::string& out, std::uint16_t value) {
  out.push_back(static_cast<char>(value & 0xFFU));
  out.push_back(static_cast<char>((value >> 8U) & 0xFFU));
}

void append_u32(std::string& out, std::uint32_t value) {
  out.push_back(static_cast<char>(value & 0xFFU));
  out.push_back(static_cast<char>((value >> 8U) & 0xFFU));
  out.push_back(static_cast<char>((value >> 16U) & 0xFFU));
  out.push_back(static_cast<char>((value >> 24U) & 0xFFU));
}

bool safe_entry_name(std::string_view name) {
  if (name.empty() || name.front() == '/' || name.front() == '\\') {
    return false;
  }
  if (name.size() >= 2U && name[1] == ':') {
    return false;
  }
  if (name.find('\\') != std::string_view::npos) {
    return false;
  }
  std::size_t start = 0;
  while (start < name.size()) {
    const std::size_t slash = name.find('/', start);
    const std::size_t end = slash == std::string_view::npos ? name.size() : slash;
    const std::string_view component = name.substr(start, end - start);
    if (component.empty() || component == "." || component == "..") {
      return false;
    }
    if (slash == std::string_view::npos) {
      break;
    }
    start = slash + 1;
  }
  return true;
}

bool read_u16(std::string_view bytes, std::size_t offset, std::uint16_t& out) {
  if (offset + 2 > bytes.size()) {
    return false;
  }
  out = static_cast<std::uint16_t>(
      static_cast<unsigned char>(bytes[offset]) |
      (static_cast<std::uint16_t>(static_cast<unsigned char>(bytes[offset + 1])) << 8U));
  return true;
}

bool read_u32(std::string_view bytes, std::size_t offset, std::uint32_t& out) {
  if (offset + 4 > bytes.size()) {
    return false;
  }
  out = static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset])) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 1])) << 8U) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 2])) << 16U) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 3])) << 24U);
  return true;
}

}  // namespace

std::string build_zip(const std::vector<ZipEntry>& entries) {
  std::string out;
  struct CentralRecord {
    std::size_t offset = 0;
  };
  std::vector<CentralRecord> records;
  records.reserve(entries.size());
  for (const ZipEntry& entry : entries) {
    const std::uint32_t crc = crc32(entry.data);
    const std::uint16_t name_length = static_cast<std::uint16_t>(entry.name.size());
    const std::uint32_t size = static_cast<std::uint32_t>(entry.data.size());
    records.push_back(CentralRecord{out.size()});
    append_u32(out, kLocalHeaderSignature);
    append_u16(out, 20);  // version needed
    append_u16(out, 0x0800);  // UTF-8 names
    append_u16(out, 0);  // method: store
    append_u16(out, kDosTime);
    append_u16(out, kDosDate);
    append_u32(out, crc);
    append_u32(out, size);
    append_u32(out, size);
    append_u16(out, name_length);
    append_u16(out, 0);
    out += entry.name;
    out += entry.data;
  }
  const std::size_t central_offset = out.size();
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const ZipEntry& entry = entries[i];
    const std::uint32_t crc = crc32(entry.data);
    const std::uint16_t name_length = static_cast<std::uint16_t>(entry.name.size());
    const std::uint32_t size = static_cast<std::uint32_t>(entry.data.size());
    append_u32(out, kCentralHeaderSignature);
    append_u16(out, 20);  // version made by
    append_u16(out, 20);  // version needed
    append_u16(out, 0x0800);
    append_u16(out, 0);
    append_u16(out, kDosTime);
    append_u16(out, kDosDate);
    append_u32(out, crc);
    append_u32(out, size);
    append_u32(out, size);
    append_u16(out, name_length);
    append_u16(out, 0);
    append_u16(out, 0);
    append_u16(out, 0);
    append_u16(out, 0);
    append_u32(out, 0);
    append_u32(out, static_cast<std::uint32_t>(records[i].offset));
    out += entry.name;
  }
  const std::size_t central_size = out.size() - central_offset;
  append_u32(out, kEndOfCentralDirectorySignature);
  append_u16(out, 0);
  append_u16(out, 0);
  append_u16(out, static_cast<std::uint16_t>(entries.size()));
  append_u16(out, static_cast<std::uint16_t>(entries.size()));
  append_u32(out, static_cast<std::uint32_t>(central_size));
  append_u32(out, static_cast<std::uint32_t>(central_offset));
  append_u16(out, 0);
  return out;
}

core::Result<std::vector<ZipEntry>> read_zip(std::string_view bytes) {
  if (bytes.size() < 22U) {
    return core::Error{core::ErrorCode::parse_error, "archive too small", "zip"};
  }
  // Locate end-of-central-directory record.
  const std::size_t min_pos = bytes.size() > 22U + 65535U ? bytes.size() - 22U - 65535U : 0;
  std::size_t eocd = std::string_view::npos;
  for (std::size_t pos = bytes.size() - 22U + 1; pos-- > min_pos;) {
    std::uint32_t signature = 0;
    if (read_u32(bytes, pos, signature) && signature == kEndOfCentralDirectorySignature) {
      eocd = pos;
      break;
    }
    if (pos == 0) {
      break;
    }
  }
  if (eocd == std::string_view::npos) {
    return core::Error{core::ErrorCode::parse_error, "end of central directory not found", "zip"};
  }
  std::uint16_t entry_count = 0;
  std::uint32_t central_size = 0;
  std::uint32_t central_offset = 0;
  if (!read_u16(bytes, eocd + 10, entry_count) || !read_u32(bytes, eocd + 12, central_size) ||
      !read_u32(bytes, eocd + 16, central_offset)) {
    return core::Error{core::ErrorCode::parse_error, "truncated central directory", "zip"};
  }
  if (static_cast<std::size_t>(central_offset) + central_size > bytes.size()) {
    return core::Error{core::ErrorCode::parse_error, "central directory out of range", "zip"};
  }
  std::vector<ZipEntry> entries;
  std::size_t cursor = central_offset;
  for (std::uint16_t i = 0; i < entry_count; ++i) {
    std::uint32_t signature = 0;
    if (!read_u32(bytes, cursor, signature) || signature != kCentralHeaderSignature) {
      return core::Error{core::ErrorCode::parse_error, "invalid central directory header", "zip"};
    }
    std::uint16_t method = 0;
    std::uint32_t compressed_size = 0;
    std::uint32_t uncompressed_size = 0;
    std::uint16_t name_length = 0;
    std::uint16_t extra_length = 0;
    std::uint16_t comment_length = 0;
    std::uint32_t local_offset = 0;
    if (!read_u16(bytes, cursor + 10, method) ||
        !read_u32(bytes, cursor + 20, compressed_size) ||
        !read_u32(bytes, cursor + 24, uncompressed_size) ||
        !read_u16(bytes, cursor + 28, name_length) ||
        !read_u16(bytes, cursor + 30, extra_length) ||
        !read_u16(bytes, cursor + 32, comment_length) ||
        !read_u32(bytes, cursor + 42, local_offset)) {
      return core::Error{core::ErrorCode::parse_error, "truncated central directory entry", "zip"};
    }
    if (method != 0 || compressed_size != uncompressed_size) {
      return core::Error{core::ErrorCode::parse_error,
                         "only uncompressed (store) zip entries are supported", "zip"};
    }
    if (cursor + 46U + name_length > bytes.size()) {
      return core::Error{core::ErrorCode::parse_error, "entry name out of range", "zip"};
    }
    const std::string name(bytes.substr(cursor + 46U, name_length));
    if (!safe_entry_name(name)) {
      return core::Error{core::ErrorCode::parse_error,
                         "archive contains an unsafe entry name", "zip"};
    }
    cursor += 46U + name_length + extra_length + comment_length;

    std::uint32_t local_signature = 0;
    std::uint16_t local_name_length = 0;
    std::uint16_t local_extra_length = 0;
    if (!read_u32(bytes, local_offset, local_signature) ||
        local_signature != kLocalHeaderSignature ||
        !read_u16(bytes, static_cast<std::size_t>(local_offset) + 26U, local_name_length) ||
        !read_u16(bytes, static_cast<std::size_t>(local_offset) + 28U, local_extra_length)) {
      return core::Error{core::ErrorCode::parse_error, "invalid local file header", "zip"};
    }
    const std::size_t data_offset =
        static_cast<std::size_t>(local_offset) + 30U + local_name_length + local_extra_length;
    if (data_offset + uncompressed_size > bytes.size()) {
      return core::Error{core::ErrorCode::parse_error, "entry data out of range", "zip"};
    }
    ZipEntry entry;
    entry.name = name;
    entry.data = std::string(bytes.substr(data_offset, uncompressed_size));
    entries.push_back(std::move(entry));
  }
  return entries;
}

}  // namespace sentinel::api
