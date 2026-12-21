#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "core/result.hpp"

namespace sentinel::api {

struct ZipEntry {
  std::string name;
  std::string data;
};

// Minimal ZIP writer (STORE method, no compression) for diagnostics and backup
// archives: UTF-8 names, CRC-32, fixed DOS timestamp (2026-01-01 00:00).
std::string build_zip(const std::vector<ZipEntry>& entries);

// Minimal ZIP reader for archives produced by build_zip (STORE method only).
core::Result<std::vector<ZipEntry>> read_zip(std::string_view bytes);

}  // namespace sentinel::api
