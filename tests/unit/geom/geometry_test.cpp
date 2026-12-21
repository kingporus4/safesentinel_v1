#include "geom/geometry.hpp"

#include <gtest/gtest.h>

#include <cmath>

using sentinel::geom::anchor_from_box;
using sentinel::geom::classify_side;
using sentinel::geom::detect_line_crossing;
using sentinel::geom::DirectionVector;
using sentinel::geom::heading_error_deg;
using sentinel::geom::LineCrossingKind;
using sentinel::geom::LineSegment;
using sentinel::geom::LineSide;
using sentinel::geom::matches_direction;
using sentinel::geom::segments_intersect;
using sentinel::geom::side_of_line;
using sentinel::geom::Vec2;
using sentinel::geom::vector_heading_deg;

TEST(GeometryTest, AnchorFromBox) {
  const Vec2 plain = anchor_from_box(0.1, 0.2, 0.5, 0.8);
  EXPECT_DOUBLE_EQ(plain.x, 0.3);
  EXPECT_DOUBLE_EQ(plain.y, 0.8);

  const Vec2 offset = anchor_from_box(0.1, 0.2, 0.5, 0.8, 0.25);
  EXPECT_DOUBLE_EQ(offset.x, 0.3);
  EXPECT_DOUBLE_EQ(offset.y, 0.8 - 0.6 * 0.25);

  const Vec2 clamped = anchor_from_box(0.0, 0.0, 1.0, 1.0, 5.0);
  EXPECT_DOUBLE_EQ(clamped.x, 0.5);
  EXPECT_DOUBLE_EQ(clamped.y, 0.0);
}

TEST(GeometryTest, SideOfLineAndClassification) {
  const LineSegment line{Vec2{0.0, 0.0}, Vec2{1.0, 0.0}};
  EXPECT_DOUBLE_EQ(side_of_line(line, Vec2{0.5, 0.2}), 0.2);
  EXPECT_DOUBLE_EQ(side_of_line(line, Vec2{0.5, -0.2}), -0.2);
  EXPECT_DOUBLE_EQ(side_of_line(line, Vec2{0.5, 0.0}), 0.0);

  EXPECT_EQ(classify_side(line, Vec2{0.5, 0.2}), LineSide::positive);
  EXPECT_EQ(classify_side(line, Vec2{0.5, -0.2}), LineSide::negative);
  EXPECT_EQ(classify_side(line, Vec2{0.5, 1e-10}), LineSide::on_line);
}

TEST(GeometryTest, SegmentsIntersect) {
  const LineSegment diagonal{Vec2{0.0, 0.0}, Vec2{1.0, 1.0}};
  EXPECT_TRUE(segments_intersect(diagonal, LineSegment{Vec2{0.0, 1.0}, Vec2{1.0, 0.0}}));
  EXPECT_FALSE(segments_intersect(diagonal, LineSegment{Vec2{0.0, 0.2}, Vec2{0.8, 1.0}}));
  // Touch at a shared endpoint.
  EXPECT_TRUE(segments_intersect(diagonal, LineSegment{Vec2{1.0, 1.0}, Vec2{1.0, 0.0}}));
  // T-junction touching the interior.
  EXPECT_TRUE(segments_intersect(diagonal, LineSegment{Vec2{0.5, 0.5}, Vec2{0.5, 1.0}}));
  // Collinear overlap and collinear disjoint.
  const LineSegment horizontal{Vec2{0.0, 0.0}, Vec2{1.0, 0.0}};
  EXPECT_TRUE(segments_intersect(horizontal, LineSegment{Vec2{0.5, 0.0}, Vec2{1.5, 0.0}}));
  EXPECT_FALSE(segments_intersect(horizontal, LineSegment{Vec2{2.0, 0.0}, Vec2{3.0, 0.0}}));
  // Disjoint parallel segments.
  EXPECT_FALSE(segments_intersect(horizontal, LineSegment{Vec2{0.0, 0.5}, Vec2{1.0, 0.5}}));
}

TEST(GeometryTest, DetectLineCrossingDirectionAndBounds) {
  // Gate a=(0.5,0) -> b=(0.5,1): side = 0.5 - x, positive on the left.
  const LineSegment gate{Vec2{0.5, 0.0}, Vec2{0.5, 1.0}};
  EXPECT_EQ(side_of_line(gate, Vec2{0.4, 0.5}) > 0.0, true);

  EXPECT_EQ(detect_line_crossing(gate, Vec2{0.4, 0.5}, Vec2{0.6, 0.5}),
            LineCrossingKind::positive_to_negative);
  EXPECT_EQ(detect_line_crossing(gate, Vec2{0.6, 0.5}, Vec2{0.4, 0.5}),
            LineCrossingKind::negative_to_positive);
  EXPECT_EQ(detect_line_crossing(gate, Vec2{0.4, 0.5}, Vec2{0.45, 0.6}),
            LineCrossingKind::none);
  // Crossing the extended line outside the gate segment does not count.
  EXPECT_EQ(detect_line_crossing(gate, Vec2{0.4, 2.0}, Vec2{0.6, 2.0}),
            LineCrossingKind::none);
  // Starting on the line does not count; arriving on it counts once.
  EXPECT_EQ(detect_line_crossing(gate, Vec2{0.5, 0.5}, Vec2{0.6, 0.5}),
            LineCrossingKind::none);
  EXPECT_EQ(detect_line_crossing(gate, Vec2{0.4, 0.5}, Vec2{0.5, 0.5}),
            LineCrossingKind::positive_to_negative);
}

TEST(GeometryTest, DirectionVectorToleranceChecks) {
  const DirectionVector allowed{Vec2{0.0, 0.0}, Vec2{1.0, 0.0}, 30.0};
  EXPECT_DOUBLE_EQ(heading_error_deg(Vec2{1.0, 0.0}, allowed), 0.0);
  EXPECT_TRUE(matches_direction(Vec2{1.0, 0.0}, allowed));

  const double radians = 30.0 * 3.14159265358979323846 / 180.0;
  const Vec2 at_limit{std::cos(radians), std::sin(radians)};
  EXPECT_NEAR(heading_error_deg(at_limit, allowed), 30.0, 1e-9);
  EXPECT_TRUE(matches_direction(at_limit, allowed));

  const double beyond = 30.5 * 3.14159265358979323846 / 180.0;
  EXPECT_FALSE(matches_direction(Vec2{std::cos(beyond), std::sin(beyond)}, allowed));
  EXPECT_NEAR(heading_error_deg(Vec2{0.0, 1.0}, allowed), 90.0, 1e-9);
  EXPECT_NEAR(heading_error_deg(Vec2{-1.0, 0.0}, allowed), 180.0, 1e-9);
  EXPECT_FALSE(matches_direction(Vec2{0.0, 0.0}, allowed));
  EXPECT_FALSE(matches_direction(Vec2{1.0, 0.0}, DirectionVector{Vec2{1.0, 1.0}, Vec2{1.0, 1.0}, 30.0}));

  DirectionVector any_direction{Vec2{0.0, 0.0}, Vec2{1.0, 0.0}, 180.0};
  EXPECT_TRUE(matches_direction(Vec2{-1.0, 0.0}, any_direction));
}

TEST(GeometryTest, VectorHeadingDegrees) {
  EXPECT_NEAR(vector_heading_deg(Vec2{1.0, 0.0}), 0.0, 1e-9);
  EXPECT_NEAR(vector_heading_deg(Vec2{0.0, 1.0}), 90.0, 1e-9);
  EXPECT_NEAR(vector_heading_deg(Vec2{0.0, -1.0}), -90.0, 1e-9);
  EXPECT_NEAR(std::abs(vector_heading_deg(Vec2{-1.0, 0.0})), 180.0, 1e-9);
}
