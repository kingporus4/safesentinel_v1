#pragma once

#include <string>
#include <string_view>

namespace sentinel::core::version {

std::string_view product_name();
std::string_view version();     // e.g. "0.1.0"
std::string_view git_sha();     // e.g. "9f2c1d3e4a5b" or "unknown"
std::string_view build_type();  // Debug / Release / ...
std::string_view schema_version();

// "0.1.0 (9f2c1d3e4a5b, Release)"
std::string full_version_string();
// "Safe Sentinel 0.1.0 (9f2c1d3e4a5b, Release)"
std::string banner();

}  // namespace sentinel::core::version
