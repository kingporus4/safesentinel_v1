#pragma once

#include <cstddef>

namespace sentinel::geom {

struct Vec2 {
  double x = 0.0;
  double y = 0.0;
};

struct LineSegment {
  Vec2 a;
  Vec2 b;
};

enum class LineSide { negative, on_line, positive };

enum class LineCrossingKind { none, positive_to_negative, negative_to_positive };

// Bottom-center anchor of a box `(x1, y1, x2, y2)` with an optional anchor
// offset fraction (0 = box bottom, positive moves the anchor up by that
// fraction of the box height; Section 6.6 AnchorExtractor).
Vec2 anchor_from_box(double x1, double y1, double x2, double y2, double anchor_offset = 0.0);

// Signed side of `point` relative to the oriented line a -> b:
// cross(b - a, point - a). Positive means left of a -> b in image coordinates
// (x right, y down).
double side_of_line(const LineSegment& line, const Vec2& point);

// Classifies a point relative to the line with a small tolerance for boundary
// computations.
LineSide classify_side(const LineSegment& line, const Vec2& point, double epsilon = 1e-9);

// Segment intersection including endpoint touching and collinear overlap.
bool segments_intersect(const LineSegment& first, const LineSegment& second);

// Detects whether the anchor movement `previous -> current` crosses the gate
// segment with a strict side change and the intersection lies within the gate
// segment. A movement starting exactly on the line does not count (avoids
// double counting); arriving exactly on the line counts once.
LineCrossingKind detect_line_crossing(const LineSegment& gate, const Vec2& previous,
                                      const Vec2& current);

// Allowed heading vector with angular tolerance (Section 6.6 DirectionVector /
// Section 8.6 R4). The allowed heading is the direction `from -> to`.
struct DirectionVector {
  Vec2 from;
  Vec2 to;
  double tolerance_deg = 30.0;
};

// Heading of a velocity vector in degrees, atan2(y, x) in [-180, 180].
double vector_heading_deg(const Vec2& vector);

// Angle between the velocity direction and the allowed direction in degrees
// [0, 180]; returns 180 for a zero-length velocity or direction.
double heading_error_deg(const Vec2& velocity, const DirectionVector& allowed);

// True when the velocity is within tolerance of the allowed direction.
bool matches_direction(const Vec2& velocity, const DirectionVector& allowed,
                       double epsilon_deg = 1e-4);

}  // namespace sentinel::geom
