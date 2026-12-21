#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <opencv2/core/mat.hpp>

#include "vision/model_adapter.hpp"

namespace sentinel::vision {

enum class ColorOrder { bgr, rgb };
enum class Normalization { scale_0_1, imagenet };
enum class TensorLayout { nchw, nhwc };

struct PreprocessSpec {
  int input_width = 640;
  int input_height = 640;
  ColorOrder color_order = ColorOrder::rgb;
  Normalization normalization = Normalization::scale_0_1;
  TensorLayout layout = TensorLayout::nchw;
  std::uint8_t pad_value = 114;  // letterbox gray (Section 6.4)
};

// Letterbox + color/normalization/layout conversion into a preallocated float32
// tensor buffer (Section 6.4 / 8.2). One instance per inference worker; not
// thread-safe.
class LetterboxPreprocessor {
 public:
  explicit LetterboxPreprocessor(PreprocessSpec spec);

  // Preprocesses a CV_8UC3 BGR frame. Fills `meta` and returns a pointer to the
  // internal buffer (1 x 3 x H x W NCHW or 1 x H x W x 3 NHWC float32), valid
  // until the next call.
  const float* preprocess(const cv::Mat& bgr, PreprocessMeta& meta);

  [[nodiscard]] std::size_t tensor_elements() const noexcept;
  [[nodiscard]] const PreprocessSpec& spec() const noexcept { return spec_; }

 private:
  PreprocessSpec spec_;
  cv::Mat resized_;
  cv::Mat canvas_;
  std::vector<float> tensor_;
};

}  // namespace sentinel::vision
