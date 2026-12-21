#pragma once

#include <string>
#include <string_view>

namespace sentinel::media {

enum class ChildEventKind {
  ignored,
  info,
  auth_error,
  decode_error,
  fatal_error,
};

struct ChildEvent {
  ChildEventKind kind = ChildEventKind::ignored;
  std::string message;
};

ChildEvent classify_child_line(std::string_view line);

}  // namespace sentinel::media
