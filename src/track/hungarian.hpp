#pragma once

#include <vector>

namespace sentinel::track {

// Maximum-weight linear assignment (Hungarian algorithm, O(n^3)).
// `weights` is a rows x cols matrix (all rows must have the same length).
// Returns one entry per row with the assigned column index, or -1 when the row
// could not be assigned to a real column (more rows than columns). When
// rows <= cols, every row is assigned. Matrices with zero rows/columns yield
// all -1 entries. Zero padding is used for non-square shapes.
std::vector<int> maximize_assignment(const std::vector<std::vector<double>>& weights);

}  // namespace sentinel::track
