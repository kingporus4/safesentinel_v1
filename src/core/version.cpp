#include "core/version.hpp"

#include "core/version_generated.hpp"

namespace sentinel::core::version {

std::string_view product_name() { return sentinel::version::kProductName; }
std::string_view version() { return sentinel::version::kVersion; }
std::string_view git_sha() { return sentinel::version::kGitSha; }
std::string_view build_type() { return sentinel::version::kBuildType; }
std::string_view schema_version() { return sentinel::version::kSchemaVersion; }

std::string full_version_string() {
  std::string out(version());
  out += " (";
  out += git_sha();
  out += ", ";
  out += build_type();
  out += ")";
  return out;
}

std::string banner() {
  std::string out(product_name());
  out += " ";
  out += full_version_string();
  return out;
}

}  // namespace sentinel::core::version
