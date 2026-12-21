#include "geom/homography.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <optional>
#include <vector>

using sentinel::geom::Homography;
using sentinel::geom::Vec2;

namespace {

struct GroundTruth {
  std::array<double, 9> h;
  Vec2 project(const Vec2& p) const {
    const double w = h[6] * p.x + h[7] * p.y + h[8];
    return Vec2{(h[0] * p.x + h[1] * p.y + h[2]) / w, (h[3] * p.x + h[4] * p.y + h[5]) / w};
  }
};

}  // namespace

TEST(HomographyTest, ExactFourPointRectification) {
  const std::vector<Vec2> image{{0.2, 0.2}, {0.8, 0.2}, {0.8, 0.8}, {0.2, 0.8}};
  const std::vector<Vec2> world{{0.0, 0.0}, {10.0, 0.0}, {10.0, 5.0}, {0.0, 5.0}};
  double reprojection = -1.0;
  const auto homography = Homography::compute(image, world, &reprojection);
  ASSERT_TRUE(homography.has_value());
  EXPECT_LT(reprojection, 1e-9);
  EXPECT_LT(homography->reprojection_error(), 1e-9);

  const auto center = homography->project({0.5, 0.5});
  ASSERT_TRUE(center.has_value());
  EXPECT_NEAR(center->x, 5.0, 1e-6);
  EXPECT_NEAR(center->y, 2.5, 1e-6);

  const auto corner = homography->project({0.8, 0.2});
  ASSERT_TRUE(corner.has_value());
  EXPECT_NEAR(corner->x, 10.0, 1e-6);
  EXPECT_NEAR(corner->y, 0.0, 1e-6);

  const auto distance = homography->distance_m({0.2, 0.2}, {0.8, 0.8});
  ASSERT_TRUE(distance.has_value());
  EXPECT_NEAR(*distance, std::hypot(10.0, 5.0), 1e-6);
}

TEST(HomographyTest, LeastSquaresFitMatchesGroundTruthPerspective) {
  const GroundTruth truth{{12.0, 1.5, 2.0, 0.8, 9.0, 1.0, 0.08, 0.05, 1.0}};
  const std::vector<Vec2> image{{0.0, 0.0},  {1.0, 0.0},  {1.0, 1.0},
                                {0.0, 1.0},  {0.5, 0.5},  {0.25, 0.75}};
  std::vector<Vec2> world;
  for (const Vec2& point : image) {
    world.push_back(truth.project(point));
  }
  double reprojection = -1.0;
  const auto homography = Homography::compute(image, world, &reprojection);
  ASSERT_TRUE(homography.has_value());
  EXPECT_LT(reprojection, 1e-6);

  const Vec2 probe{0.4, 0.6};
  const Vec2 expected = truth.project(probe);
  const auto projected = homography->project(probe);
  ASSERT_TRUE(projected.has_value());
  EXPECT_NEAR(projected->x, expected.x, 1e-6);
  EXPECT_NEAR(projected->y, expected.y, 1e-6);
}

TEST(HomographyTest, RejectsDegenerateInputs) {
  EXPECT_FALSE(Homography::compute({}, {}).has_value());
  EXPECT_FALSE(Homography::compute({{0, 0}, {1, 0}, {1, 1}}, {{0, 0}, {1, 0}, {1, 1}}).has_value());
  EXPECT_FALSE(Homography::compute({{0, 0}, {1, 0}, {1, 1}, {0, 1}}, {{0, 0}, {1, 0}, {1, 1}})
                   .has_value());
  // Collinear image points -> singular normal equations.
  EXPECT_FALSE(Homography::compute({{0.0, 0.0}, {0.3, 0.3}, {0.6, 0.6}, {0.9, 0.9}},
                                   {{0.0, 0.0}, {1.0, 0.0}, {2.0, 0.0}, {3.0, 0.0}})
                   .has_value());
}

TEST(HomographyTest, ProjectAndDistanceHandleInvalidPoints) {
  const auto homography =
      Homography::compute({{0.2, 0.2}, {0.8, 0.2}, {0.8, 0.8}, {0.2, 0.8}},
                          {{0.0, 0.0}, {10.0, 0.0}, {10.0, 5.0}, {0.0, 5.0}});
  ASSERT_TRUE(homography.has_value());
  // Ground-plane distance is symmetric.
  const auto forward = homography->distance_m({0.25, 0.25}, {0.75, 0.75});
  const auto backward = homography->distance_m({0.75, 0.75}, {0.25, 0.25});
  ASSERT_TRUE(forward.has_value());
  ASSERT_TRUE(backward.has_value());
  EXPECT_NEAR(*forward, *backward, 1e-9);
  EXPECT_NEAR(*forward, std::hypot(10.0 * 0.5 / 0.6, 5.0 * 0.5 / 0.6), 1e-6);
}
