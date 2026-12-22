#include "desktop/desktop_util.hpp"

#include <cstdio>
#include <cwchar>

namespace sentinel::desktop {
namespace {

std::wstring read_environment(const wchar_t* name) {
  const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
  if (needed == 0) {
    return {};
  }
  std::wstring value(static_cast<std::size_t>(needed), L'\0');
  const DWORD written = GetEnvironmentVariableW(name, value.data(), needed);
  if (written == 0 || written >= needed) {
    return {};
  }
  value.resize(static_cast<std::size_t>(written));
  return value;
}

}  // namespace

std::wstring widen(std::string_view utf8) {
  if (utf8.empty()) {
    return {};
  }
  const int size = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                       nullptr, 0);
  if (size <= 0) {
    return {};
  }
  std::wstring out(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), size);
  return out;
}

std::string narrow(std::wstring_view wide) {
  if (wide.empty()) {
    return {};
  }
  const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                       nullptr, 0, nullptr, nullptr);
  if (size <= 0) {
    return {};
  }
  std::string out(static_cast<std::size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), size,
                      nullptr, nullptr);
  return out;
}

std::filesystem::path executable_directory() {
  std::wstring buffer(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length =
        GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0) {
      return {};
    }
    if (static_cast<std::size_t>(length) < buffer.size()) {
      buffer.resize(static_cast<std::size_t>(length));
      return std::filesystem::path(buffer).parent_path();
    }
    if (buffer.size() >= 32768U) {
      return {};
    }
    buffer.resize(buffer.size() * 2);
  }
}

std::filesystem::path per_user_base_directory() {
  const std::wstring local_app_data = read_environment(L"LOCALAPPDATA");
  if (!local_app_data.empty()) {
    return std::filesystem::path(local_app_data) / "SafeSentinel";
  }
  return executable_directory() / "SafeSentinel";
}

std::wstring format_hresult(HRESULT result) {
  wchar_t buffer[24];
  std::swprintf(buffer, sizeof(buffer) / sizeof(buffer[0]), L"0x%08lX",
                static_cast<unsigned long>(static_cast<unsigned int>(result)));
  return buffer;
}

std::wstring truncate_for_display(std::wstring text, std::size_t max_chars) {
  if (text.size() <= max_chars) {
    return text;
  }
  if (max_chars <= 3U) {
    text.resize(max_chars);
    return text;
  }
  text.resize(max_chars - 3U);
  text += L"...";
  return text;
}

}  // namespace sentinel::desktop
