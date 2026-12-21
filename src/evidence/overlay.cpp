#include "evidence/overlay.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

namespace sentinel::evidence {
namespace {

const cv::Scalar kBoxColor(0, 230, 0);
const cv::Scalar kHighlightColor(0, 120, 255);
const cv::Scalar kLabelBackground(30, 30, 30);
const cv::Scalar kLabelText(245, 245, 245);

int to_pixel(double normalized, int extent) {
  return static_cast<int>(std::lround(normalized * static_cast<double>(extent)));
}

}  // namespace

void render_overlay(cv::Mat& bgr, const std::vector<OverlayBox>& boxes,
                    const OverlayOptions& options) {
  if (bgr.empty() || bgr.type() != CV_8UC3) {
    throw std::invalid_argument("render_overlay requires a non-empty CV_8UC3 frame");
  }
  const double font_scale = std::max(0.2, options.font_scale);
  const int thickness = std::max(1, options.line_thickness);
  const int font = cv::FONT_HERSHEY_SIMPLEX;
  for (const OverlayBox& box : boxes) {
    const int left = std::clamp(to_pixel(box.x1, bgr.cols), 0, bgr.cols - 1);
    const int top = std::clamp(to_pixel(box.y1, bgr.rows), 0, bgr.rows - 1);
    const int right = std::clamp(to_pixel(box.x2, bgr.cols), 0, bgr.cols - 1);
    const int bottom = std::clamp(to_pixel(box.y2, bgr.rows), 0, bgr.rows - 1);
    if (right <= left || bottom <= top) {
      continue;
    }
    const cv::Scalar color = box.highlight ? kHighlightColor : kBoxColor;
    if (options.draw_boxes) {
      cv::rectangle(bgr, cv::Point(left, top), cv::Point(right, bottom), color, thickness);
    }
    if (!options.draw_labels || box.label.empty()) {
      continue;
    }
    int baseline = 0;
    const cv::Size text_size =
        cv::getTextSize(box.label, font, font_scale, 1, &baseline);
    const int text_top = std::max(0, top - text_size.height - 4);
    const int text_left = std::clamp(left, 0, std::max(0, bgr.cols - text_size.width - 6));
    cv::rectangle(bgr, cv::Point(text_left, text_top),
                  cv::Point(std::min(bgr.cols - 1, text_left + text_size.width + 4),
                            std::min(bgr.rows - 1, text_top + text_size.height + 4)),
                  color, cv::FILLED);
    cv::putText(bgr, box.label, cv::Point(text_left + 2, text_top + text_size.height + 1), font,
                font_scale, kLabelBackground, 1, cv::LINE_AA);
  }

  std::string banner;
  const auto append = [&banner](const std::string& part) {
    if (part.empty()) {
      return;
    }
    if (!banner.empty()) {
      banner += " | ";
    }
    banner += part;
  };
  append(options.camera_name);
  append(options.rule_name);
  append(options.timestamp_text);
  if (!banner.empty()) {
    int baseline = 0;
    const double banner_scale = font_scale * 1.15;
    const cv::Size text_size = cv::getTextSize(banner, font, banner_scale, 1, &baseline);
    const int x = 4;
    const int y = 4;
    cv::rectangle(bgr, cv::Point(x, y),
                  cv::Point(std::min(bgr.cols - 1, x + text_size.width + 8),
                            std::min(bgr.rows - 1, y + text_size.height + 8)),
                  kLabelBackground, cv::FILLED);
    cv::putText(bgr, banner, cv::Point(x + 4, y + text_size.height + 4), font, banner_scale,
                kLabelText, 1, cv::LINE_AA);
  }
}

std::vector<OverlayBox> overlay_boxes_from_tracks(
    const std::vector<sentinel::track::Track>& tracks) {
  std::vector<OverlayBox> boxes;
  boxes.reserve(tracks.size());
  for (const sentinel::track::Track& track : tracks) {
    if (track.state == sentinel::track::TrackState::removed) {
      continue;
    }
    OverlayBox box;
    box.x1 = track.box.x1;
    box.y1 = track.box.y1;
    box.x2 = track.box.x2;
    box.y2 = track.box.y2;
    box.label = track.class_name + " #" + std::to_string(track.id);
    box.highlight = track.state == sentinel::track::TrackState::confirmed;
    boxes.push_back(std::move(box));
  }
  return boxes;
}

cv::Mat render_evidence_frame(const cv::Mat& source_bgr, const std::vector<OverlayBox>& boxes,
                              const std::vector<vision::PrivacyMaskDefinition>& masks,
                              const OverlayOptions& options) {
  cv::Mat copy = source_bgr.clone();
  vision::apply_privacy_masks(copy, masks, vision::PrivacyMaskStage::evidence);
  render_overlay(copy, boxes, options);
  return copy;
}

EncodedJpeg encode_jpeg(const cv::Mat& bgr, int quality) {
  EncodedJpeg encoded;
  if (bgr.empty() || bgr.type() != CV_8UC3) {
    return encoded;
  }
  const std::vector<int> params{cv::IMWRITE_JPEG_QUALITY, std::clamp(quality, 1, 100)};
  try {
    std::vector<std::uint8_t> bytes;
    if (cv::imencode(".jpg", bgr, bytes, params) && !bytes.empty()) {
      encoded.ok = true;
      encoded.bytes = std::move(bytes);
    }
  } catch (const cv::Exception&) {
    encoded.ok = false;
  }
  return encoded;
}

namespace {

cv::Mat decode_jpeg_bytes(const std::uint8_t* data, std::size_t size) {
  if (data == nullptr || size == 0 || size > static_cast<std::size_t>(INT_MAX)) {
    return {};
  }
  try {
    cv::Mat wrapped(1, static_cast<int>(size), CV_8U, const_cast<std::uint8_t*>(data));
    return cv::imdecode(wrapped, cv::IMREAD_COLOR);
  } catch (const cv::Exception&) {
    return {};
  }
}

}  // namespace

cv::Mat decode_jpeg(const std::vector<std::uint8_t>& bytes) {
  return decode_jpeg_bytes(bytes.data(), bytes.size());
}

cv::Mat decode_jpeg(std::string_view bytes) {
  return decode_jpeg_bytes(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
}

}  // namespace sentinel::evidence
