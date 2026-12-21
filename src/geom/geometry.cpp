#include "geom/geometry.hpp"

#include <algorithm>
#include <cmath>

namespace sentinel::geom {
namespace {

constexpr double kPi = 3.14159265358979323846;

double cross(const Vec2& a, const Vec2& b) { return a.x * b.y - a.y * b.x; }

Vec2 subtract(const Vec2& a, const Vec2& b) { return Vec2{a.x - b.x, a.y - b.y}; }

bool on_segment(const Vec2& a, const Vec2& b, const Vec2& point) {
  constexpr double epsilon = 1e-9;
  return point.x >= std::min(a.x, b.x) - epsilon && point.x <= std::max(a.x, b.x) + epsilon &&
         point.y >= std::min(a.y, b.y) - epsilon && point.y <= std::max(a.y, b.y) + epsilon;
}

}  // namespace

Vec2 anchor_from_box(double x1, double y1, double x2, double y2, double anchor_offset) {
  const double offset = std::clamp(anchor_offset, 0.0, 1.0);
  return Vec2{(x1 + x2) * 0.5, y2 - (y2 - y1) * offset};
}

double side_of_line(const LineSegment& line, const Vec2& point) {
  return cross(subtract(line.b, line.a), subtract(point, line.a));
}

LineSide classify_side(const LineSegment& line, const Vec2& point, double epsilon) {
  const double value = side_of_line(line, point);
  if (value > epsilon) {
    return LineSide::positive;
  }
  if (value < -epsilon) {
    return LineSide::negative;
  }
  return LineSide::on_line;
}

bool segments_intersect(const LineSegment& first, const LineSegment& second) {
  const double o1 = side_of_line(first, second.a);
  const double o2 = side_of_line(first, second.b);
  const double o3 = side_of_line(second, first.a);
  const double o4 = side_of_line(second, first.b);
  constexpr double epsilon = 1e-9;
  if (((o1 > epsilon && o2 < -epsilon) || (o1 < -epsilon && o2 > epsilon)) &&
      ((o3 > epsilon && o4 < -epsilon) || (o3 < -epsilon && o4 > epsilon))) {
    return true;
  }
  if (std::abs(o1) <= epsilon && on_segment(first.a, first.b, second.a)) {
    return true;
  }
  if (std::abs(o2) <= epsilon && on_segment(first.a, first.b, second.b)) {
    return true;
  }
  if (std::abs(o3) <= epsilon && on_segment(second.a, second.b, first.a)) {
    return true;
  }
  if (std::abs(o4) <= epsilon && on_segment(second.a, second.b, first.b)) {
    return true;
  }
  return false;
}

LineCrossingKind detect_line_crossing(const LineSegment& gate, const Vec2& previous,
                                      const Vec2& current) {
  const double before = side_of_line(gate, previous);
  const double after = side_of_line(gate, current);
  constexpr double epsilon = 1e-9;
  if (std::abs(before) <= epsilon) {
    return LineCrossingKind::none;
  }
  LineCrossingKind kind = LineCrossingKind::none;
  if (before > epsilon && after <= epsilon) {
    kind = LineCrossingKind::positive_to_negative;
  } else if (before < -epsilon && after >= -epsilon) {
    kind = LineCrossingKind::negative_to_positive;
  } else {
    return LineCrossingKind::none;
  }
  if (!segments_intersect(gate, LineSegment{previous, current})) {
    return LineCrossingKind::none;
  }
  return kind;
}

double vector_heading_deg(const Vec2& vector) {
  return std::atan2(vector.y, vector.x) * (180.0 / kPi);
}

double heading_error_deg(const Vec2& velocity, const DirectionVector& allowed) {
  const Vec2 allowed_vector = subtract(allowed.to, allowed.from);
  const double velocity_length = std::hypot(velocity.x, velocity.y);
  const double allowed_length = std::hypot(allowed_vector.x, allowed_vector.y);
  if (velocity_length <= 1e-12 || allowed_length <= 1e-12) {
    return 180.0;
  }
  const double dot = velocity.x * allowed_vector.x + velocity.y * allowed_vector.y;
  const double cosine = std::clamp(dot / (velocity_length * allowed_length), -1.0, 1.0);
  return std::acos(cosine) * (180.0 / kPi);
}

bool matches_direction(const Vec2& velocity, const DirectionVector& allowed, double epsilon_deg) {
  const double allowed_vector_length = std::hypot(allowed.to.x - allowed.from.x,
                                                  allowed.to.y - allowed.from.y);
  if (std::hypot(velocity.x, velocity.y) <= 1e-12 || allowed_vector_length <= 1e-12) {
    return false;
  }
  return (allowed.tolerance_deg >= 180.0 - epsilon_deg) ||
         heading_error_deg(velocity, allowed) <= allowed.tolerance_deg + epsilon_deg;
}

}  // namespace sentinel::geom
