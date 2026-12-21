#include "core/env.hpp"

#include <cstdlib>
#include <string>

namespace sentinel::core {

std::optional<std::string> read_env(std::string_view name) {
  if (name.empty()) {
    return std::nullopt;
  }
  const std::string key(name);
#ifdef _WIN32
  char* value = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&value, &length, key.c_str()) != 0 || value == nullptr) {
    return std::nullopt;
  }
  std::string result(value);
  std::free(value);
  return result;
#else
  const char* value = std::getenv(key.c_str());
  if (value == nullptr) {
    return std::nullopt;
  }
  return std::string(value);
#endif
}

}  // namespace sentinel::core
