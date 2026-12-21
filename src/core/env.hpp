#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace sentinel::core {

// Returns the value of the environment variable `name`, or std::nullopt when
// the variable is unset. An empty value is returned as an empty string.
// Windows-safe (_dupenv_s) so strict MSVC warning builds stay clean.
std::optional<std::string> read_env(std::string_view name);

}  // namespace sentinel::core
