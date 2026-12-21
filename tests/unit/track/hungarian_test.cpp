#include "track/hungarian.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <vector>

using sentinel::track::maximize_assignment;

namespace {

double total_weight(const std::vector<std::vector<double>>& weights,
                    const std::vector<int>& assignment) {
  double total = 0.0;
  for (std::size_t row = 0; row < assignment.size(); ++row) {
    if (assignment[row] >= 0) {
      total += weights[row][static_cast<std::size_t>(assignment[row])];
    }
  }
  return total;
}

}  // namespace

TEST(HungarianTest, SolvesSquareMaximumWeightAssignment) {
  const std::vector<std::vector<double>> weights{
      {1.0, 5.0},
      {3.0, 4.0},
  };
  const auto assignment = maximize_assignment(weights);
  ASSERT_EQ(assignment.size(), 2U);
  EXPECT_EQ(assignment[0], 1);
  EXPECT_EQ(assignment[1], 0);
  EXPECT_DOUBLE_EQ(total_weight(weights, assignment), 8.0);

  const std::vector<std::vector<double>> diagonal{
      {10.0, 1.0, 2.0},
      {1.0, 10.0, 1.0},
      {2.0, 1.0, 10.0},
  };
  const auto diagonal_assignment = maximize_assignment(diagonal);
  ASSERT_EQ(diagonal_assignment.size(), 3U);
  EXPECT_EQ(diagonal_assignment[0], 0);
  EXPECT_EQ(diagonal_assignment[1], 1);
  EXPECT_EQ(diagonal_assignment[2], 2);
  EXPECT_DOUBLE_EQ(total_weight(diagonal, diagonal_assignment), 30.0);
}

TEST(HungarianTest, SolvesRectangularMatrices) {
  const std::vector<std::vector<double>> weights{
      {0.9, 0.1, 0.5},
      {0.2, 0.8, 0.7},
  };
  const auto assignment = maximize_assignment(weights);
  ASSERT_EQ(assignment.size(), 2U);
  EXPECT_EQ(assignment[0], 0);
  EXPECT_EQ(assignment[1], 1);
  EXPECT_NEAR(total_weight(weights, assignment), 1.7, 1e-12);

  // More rows than columns: one row stays unassigned, columns are unique.
  const std::vector<std::vector<double>> tall{
      {1.0, 0.0},
      {0.0, 1.0},
      {1.0, 1.0},
  };
  const auto tall_assignment = maximize_assignment(tall);
  ASSERT_EQ(tall_assignment.size(), 3U);
  int assigned = 0;
  for (int column : tall_assignment) {
    if (column >= 0) {
      ++assigned;
    }
  }
  EXPECT_EQ(assigned, 2);
  EXPECT_NEAR(total_weight(tall, tall_assignment), 2.0, 1e-12);
  const int a = tall_assignment[0];
  const int b = tall_assignment[1];
  const int c = tall_assignment[2];
  EXPECT_TRUE((a != b || a < 0 || b < 0) && (a != c || a < 0 || c < 0) &&
              (b != c || b < 0 || c < 0));
}

TEST(HungarianTest, HandlesEmptyAndZeroMatrices) {
  EXPECT_TRUE(maximize_assignment({}).empty());
  const auto no_columns = maximize_assignment(std::vector<std::vector<double>>(2));
  ASSERT_EQ(no_columns.size(), 2U);
  EXPECT_EQ(no_columns[0], -1);
  EXPECT_EQ(no_columns[1], -1);
}

TEST(HungarianTest, FindsOptimalOnRandomizedMatrices) {
  const std::vector<std::vector<double>> weights{
      {0.1, 0.4, 0.2, 0.9},
      {0.5, 0.5, 0.3, 0.2},
      {0.8, 0.1, 0.1, 0.3},
  };
  const auto assignment = maximize_assignment(weights);
  ASSERT_EQ(assignment.size(), 3U);
  EXPECT_EQ(assignment[0], 3);
  EXPECT_EQ(assignment[2], 0);
  EXPECT_NEAR(total_weight(weights, assignment), 0.9 + 0.5 + 0.8, 1e-12);
}
