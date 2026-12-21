#include "geom/polygon.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include <opencv2/core.hpp>

using sentinel::geom::point_in_polygon;
using sentinel::geom::Point;
using sentinel::geom::Polygon;
using sentinel::geom::polygon_area;
using sentinel::geom::rasterize_union_mask;

namespace {

Polygon unit_square() { return {{0.0F, 0.0F}, {1.0F, 0.0F}, {1.0F, 1.0F}, {0.0F, 1.0F}}; }

Polygon square(float x1, float y1, float x2, float y2) {
  return {{x1, y1}, {x2, y1}, {x2, y2}, {x1, y2}};
}

Polygon concave_l() {
  return {{0.1F, 0.1F}, {0.9F, 0.1F}, {0.9F, 0.4F}, {0.4F, 0.4F},
          {0.4F, 0.9F}, {0.1F, 0.9F}};
}

}  // namespace

TEST(PolygonTest, PointInPolygonSquareBoundaries) {
  const Polygon square_poly = square(0.2F, 0.2F, 0.8F, 0.8F);
  EXPECT_TRUE(point_in_polygon({0.5F, 0.5F}, square_poly));
  EXPECT_FALSE(point_in_polygon({0.1F, 0.5F}, square_poly));
  EXPECT_FALSE(point_in_polygon({0.5F, 0.9F}, square_poly));
  // Boundary edges and vertices count as inside.
  EXPECT_TRUE(point_in_polygon({0.2F, 0.5F}, square_poly));
  EXPECT_TRUE(point_in_polygon({0.5F, 0.8F}, square_poly));
  EXPECT_TRUE(point_in_polygon({0.2F, 0.2F}, square_poly));
  EXPECT_TRUE(point_in_polygon({0.8F, 0.8F}, square_poly));
  EXPECT_FALSE(point_in_polygon({0.199F, 0.5F}, square_poly));
}

TEST(PolygonTest, PointInPolygonConcaveAndExtremes) {
  const Polygon l_shape = concave_l();
  EXPECT_TRUE(point_in_polygon({0.25F, 0.25F}, l_shape));  // horizontal arm
  EXPECT_TRUE(point_in_polygon({0.25F, 0.7F}, l_shape));   // vertical arm
  EXPECT_FALSE(point_in_polygon({0.7F, 0.7F}, l_shape));   // notch
  EXPECT_FALSE(point_in_polygon({0.6F, 0.5F}, l_shape));   // notch below the arm

  const Polygon full = unit_square();
  EXPECT_TRUE(point_in_polygon({0.0F, 0.0F}, full));
  EXPECT_TRUE(point_in_polygon({1.0F, 1.0F}, full));
  EXPECT_TRUE(point_in_polygon({0.999F, 0.001F}, full));
  EXPECT_FALSE(point_in_polygon({1.001F, 0.5F}, full));

  EXPECT_FALSE(point_in_polygon({0.5F, 0.5F}, Polygon{}));
  EXPECT_FALSE(point_in_polygon({0.5F, 0.5F}, Polygon{{0.0F, 0.0F}, {1.0F, 1.0F}}));
}

TEST(PolygonTest, PolygonArea) {
  EXPECT_DOUBLE_EQ(polygon_area(unit_square()), 1.0);
  EXPECT_NEAR(polygon_area(square(0.2F, 0.3F, 0.8F, 0.7F)), 0.24, 1e-6);
  EXPECT_NEAR(polygon_area(Polygon{{0.0F, 0.0F}, {1.0F, 0.0F}, {0.0F, 1.0F}}), 0.5, 1e-9);
  EXPECT_NEAR(polygon_area(concave_l()), 0.39, 1e-6);  // 0.8*0.3 + 0.3*0.5
  EXPECT_DOUBLE_EQ(polygon_area(Polygon{{0.0F, 0.0F}, {1.0F, 1.0F}}), 0.0);
}

TEST(PolygonTest, RasterizeUnionMask) {
  const int width = 100;
  const int height = 100;
  const cv::Mat mask = rasterize_union_mask(width, height, {square(0.2F, 0.4F, 0.8F, 0.9F)});
  ASSERT_EQ(mask.rows, height);
  ASSERT_EQ(mask.cols, width);
  ASSERT_EQ(mask.type(), CV_8U);
  EXPECT_EQ(mask.at<std::uint8_t>(60, 50), 255);   // pixel center (0.505, 0.605)
  EXPECT_EQ(mask.at<std::uint8_t>(10, 10), 0);
  EXPECT_EQ(mask.at<std::uint8_t>(95, 50), 0);
  EXPECT_EQ(mask.at<std::uint8_t>(60, 10), 0);
  EXPECT_NEAR(cv::countNonZero(mask), 3000, 60);

  const cv::Mat union_mask =
      rasterize_union_mask(width, height, {square(0.1F, 0.1F, 0.4F, 0.4F),
                                           square(0.6F, 0.6F, 0.9F, 0.9F)});
  EXPECT_EQ(union_mask.at<std::uint8_t>(25, 25), 255);
  EXPECT_EQ(union_mask.at<std::uint8_t>(75, 75), 255);
  EXPECT_EQ(union_mask.at<std::uint8_t>(50, 50), 0);
  EXPECT_NEAR(cv::countNonZero(union_mask), 1800, 80);

  const cv::Mat dilated =
      rasterize_union_mask(width, height, {square(0.2F, 0.4F, 0.8F, 0.9F)}, 2);
  EXPECT_EQ(dilated.at<std::uint8_t>(38, 50), 255);  // 2 px above the original top edge
  EXPECT_GT(cv::countNonZero(dilated), cv::countNonZero(mask));

  EXPECT_EQ(cv::countNonZero(rasterize_union_mask(width, height, {})), 0);
}
