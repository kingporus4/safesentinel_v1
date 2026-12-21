#include "vision/preprocess.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

#include <opencv2/imgproc.hpp>

namespace sentinel::vision {
namespace {

constexpr std::array<float, 3> kImageNetMean{0.485F, 0.456F, 0.406F};
constexpr std::array<float, 3> kImageNetStd{0.229F, 0.224F, 0.225F};

float normalize_value(std::uint8_t raw, int channel, Normalization normalization) {
  const float scaled = static_cast<float>(raw) / 255.0F;
  if (normalization == Normalization::imagenet) {
    return (scaled - kImageNetMean[static_cast<std::size_t>(channel)]) /
           kImageNetStd[static_cast<std::size_t>(channel)];
  }
  return scaled;
}

}  // namespace

LetterboxPreprocessor::LetterboxPreprocessor(PreprocessSpec spec) : spec_(spec) {
  if (spec_.input_width < 32 || spec_.input_width > 4096 || spec_.input_height < 32 ||
      spec_.input_height > 4096) {
    throw std::invalid_argument("LetterboxPreprocessor input size out of range (32..4096)");
  }
  tensor_.resize(static_cast<std::size_t>(spec_.input_width) *
                 static_cast<std::size_t>(spec_.input_height) * 3U);
}

std::size_t LetterboxPreprocessor::tensor_elements() const noexcept { return tensor_.size(); }

const float* LetterboxPreprocessor::preprocess(const cv::Mat& bgr, PreprocessMeta& meta) {
  if (bgr.empty() || bgr.type() != CV_8UC3) {
    throw std::invalid_argument("LetterboxPreprocessor requires a non-empty CV_8UC3 frame");
  }
  const int src_w = bgr.cols;
  const int src_h = bgr.rows;
  const int in_w = spec_.input_width;
  const int in_h = spec_.input_height;
  const double scale = std::min(static_cast<double>(in_w) / src_w,
                                static_cast<double>(in_h) / src_h);
  const int dst_w = std::clamp(static_cast<int>(std::lround(src_w * scale)), 1, in_w);
  const int dst_h = std::clamp(static_cast<int>(std::lround(src_h * scale)), 1, in_h);
  const int pad_x = (in_w - dst_w) / 2;
  const int pad_y = (in_h - dst_h) / 2;

  meta.source_width = src_w;
  meta.source_height = src_h;
  meta.input_width = in_w;
  meta.input_height = in_h;
  meta.scale = static_cast<float>(scale);
  meta.pad_x = static_cast<float>(pad_x);
  meta.pad_y = static_cast<float>(pad_y);

  cv::resize(bgr, resized_, cv::Size(dst_w, dst_h), 0.0, 0.0, cv::INTER_LINEAR);
  canvas_.create(in_h, in_w, CV_8UC3);
  canvas_.setTo(cv::Scalar::all(spec_.pad_value));
  resized_.copyTo(canvas_(cv::Rect(pad_x, pad_y, dst_w, dst_h)));

  const bool rgb = spec_.color_order == ColorOrder::rgb;
  const bool nchw = spec_.layout == TensorLayout::nchw;
  const std::size_t plane =
      static_cast<std::size_t>(in_w) * static_cast<std::size_t>(in_h);
  for (int y = 0; y < in_h; ++y) {
    const auto* row = canvas_.ptr<std::uint8_t>(y);
    for (int x = 0; x < in_w; ++x) {
      const std::uint8_t b = row[x * 3 + 0];
      const std::uint8_t g = row[x * 3 + 1];
      const std::uint8_t r = row[x * 3 + 2];
      const std::uint8_t c0 = rgb ? r : b;
      const std::uint8_t c1 = g;
      const std::uint8_t c2 = rgb ? b : r;
      const float v0 = normalize_value(c0, 0, spec_.normalization);
      const float v1 = normalize_value(c1, 1, spec_.normalization);
      const float v2 = normalize_value(c2, 2, spec_.normalization);
      if (nchw) {
        const std::size_t offset =
            static_cast<std::size_t>(y) * static_cast<std::size_t>(in_w) +
            static_cast<std::size_t>(x);
        tensor_[offset] = v0;
        tensor_[plane + offset] = v1;
        tensor_[2 * plane + offset] = v2;
      } else {
        const std::size_t offset =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(in_w) +
             static_cast<std::size_t>(x)) *
            3U;
        tensor_[offset] = v0;
        tensor_[offset + 1] = v1;
        tensor_[offset + 2] = v2;
      }
    }
  }
  return tensor_.data();
}

}  // namespace sentinel::vision
