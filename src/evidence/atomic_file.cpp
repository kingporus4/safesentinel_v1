#include "evidence/atomic_file.hpp"

#include <cerrno>
#include <cstring>
#include <fstream>
#include <string>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cstdio>
#endif

namespace sentinel::evidence {
namespace {

using core::Error;
using core::ErrorCode;

std::filesystem::path temp_path_for(const std::filesystem::path& final_path) {
  std::filesystem::path temp = final_path;
  temp += ".tmp";
  return temp;
}

#ifdef _WIN32
std::string last_windows_error(DWORD code) {
  wchar_t* buffer = nullptr;
  const DWORD flags =
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
  const DWORD length =
      FormatMessageW(flags, nullptr, code, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
  if (length == 0 || buffer == nullptr) {
    return "Win32 error " + std::to_string(code);
  }
  std::wstring wide(buffer, length);
  LocalFree(buffer);
  while (!wide.empty() && (wide.back() == L'\r' || wide.back() == L'\n' || wide.back() == L' ')) {
    wide.pop_back();
  }
  const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                       nullptr, 0, nullptr, nullptr);
  if (size <= 0) {
    return "Win32 error " + std::to_string(code);
  }
  std::string text(static_cast<std::size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), text.data(), size,
                      nullptr, nullptr);
  return text;
}
#endif

}  // namespace

core::Status ensure_parent_directory(const std::filesystem::path& path) {
  const std::filesystem::path parent = path.parent_path();
  if (parent.empty()) {
    return core::Status::success();
  }
  std::error_code ec;
  std::filesystem::create_directories(parent, ec);
  if (ec) {
    return core::Status::error(ErrorCode::io_error,
                               "cannot create directory '" + parent.string() + "': " + ec.message(),
                               "evidence");
  }
  return core::Status::success();
}

core::Status atomic_replace_file(const std::filesystem::path& temp_path,
                                 const std::filesystem::path& final_path) {
  const core::Status parent = ensure_parent_directory(final_path);
  if (!parent) {
    return parent;
  }
#ifdef _WIN32
  if (MoveFileExW(temp_path.wstring().c_str(), final_path.wstring().c_str(),
                  MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0) {
    return core::Status::error(ErrorCode::io_error,
                               "cannot replace '" + final_path.string() + "': " +
                                   last_windows_error(GetLastError()),
                               "evidence");
  }
  return core::Status::success();
#else
  if (std::rename(temp_path.string().c_str(), final_path.string().c_str()) != 0) {
    return core::Status::error(ErrorCode::io_error,
                               "cannot replace '" + final_path.string() + "': " +
                                   std::strerror(errno),
                               "evidence");
  }
  return core::Status::success();
#endif
}

core::Status write_file_atomic(const std::filesystem::path& final_path,
                               std::span<const std::uint8_t> bytes) {
  const core::Status parent = ensure_parent_directory(final_path);
  if (!parent) {
    return parent;
  }
  const std::filesystem::path temp_path = temp_path_for(final_path);
  {
    std::ofstream stream(temp_path, std::ios::binary | std::ios::trunc);
    if (!stream) {
      return core::Status::error(ErrorCode::io_error,
                                 "cannot open temporary file '" + temp_path.string() + "'",
                                 "evidence");
    }
    if (!bytes.empty()) {
      stream.write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
    }
    stream.flush();
    if (!stream.good()) {
      stream.close();
      std::error_code ignored;
      std::filesystem::remove(temp_path, ignored);
      return core::Status::error(ErrorCode::io_error,
                                 "cannot write temporary file '" + temp_path.string() + "'",
                                 "evidence");
    }
    stream.close();
  }
  const core::Status replaced = atomic_replace_file(temp_path, final_path);
  if (!replaced) {
    std::error_code ignored;
    std::filesystem::remove(temp_path, ignored);
  }
  return replaced;
}

}  // namespace sentinel::evidence
