#pragma once

#include <string>

namespace sentinel::vision {

// Detection output contract (Section 6.4). Box and anchor coordinates are
// normalized [0,1] in the original analysis frame; anchor is bottom-center.
struct Detection {
  int class_id = -1;
  std::string class_name;
  float score = 0.0F;
  float x1 = 0.0F;
  float y1 = 0.0F;
  float x2 = 0.0F;
  float y2 = 0.0F;
  float anchor_x = 0.0F;
  float anchor_y = 0.0F;
};

}  // namespace sentinel::vision
