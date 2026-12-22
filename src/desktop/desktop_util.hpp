#pragma once

#include <windows.h>

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace sentinel::desktop {

std::wstring widen(std::string_view utf8);
std::string narrow(std::wstring_view wide);

std::filesystem::path executable_directory();
// Per-user state root: %LOCALAPPDATA%\SafeSentinel (falls back to a directory
// next to the executable when LOCALAPPDATA is unavailable).
std::filesystem::path per_user_base_directory();

std::wstring format_hresult(HRESULT result);
std::wstring truncate_for_display(std::wstring text, std::size_t max_chars);

}  // namespace sentinel::desktop
