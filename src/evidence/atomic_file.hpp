#pragma once

#include <cstdint>
#include <filesystem>
#include <span>

#include "core/result.hpp"

namespace sentinel::evidence {

// Ensures the parent directory of `path` exists.
core::Status ensure_parent_directory(const std::filesystem::path& path);

// Atomically replaces `final_path` with `temp_path` (expected to live in the
// same directory / volume). Windows: MoveFileExW with MOVEFILE_REPLACE_EXISTING
// and MOVEFILE_WRITE_THROUGH; POSIX: rename(2).
core::Status atomic_replace_file(const std::filesystem::path& temp_path,
                                 const std::filesystem::path& final_path);

// Writes `bytes` to `<final_path>.tmp`, flushes and closes the file, then
// atomically replaces `final_path`. The temporary file is removed on failure.
core::Status write_file_atomic(const std::filesystem::path& final_path,
                               std::span<const std::uint8_t> bytes);

}  // namespace sentinel::evidence
