#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <opencv2/core/mat.hpp>

#include "track/tracker.hpp"
#include "vision/privacy_mask.hpp"

namespace sentinel::evidence {

// One normalized box drawn on evidence frames / snapshots.
struct OverlayBox {
  float x1 = 0.0F;
  float y1 = 0.0F;
  float x2 = 0.0F;
  float y2 = 0.0F;
  std::string label;      // e.g. "person #7"
  bool highlight = false; // emphasized (e.g. confirmed subject)
};

struct OverlayOptions {
  bool draw_boxes = true;
  bool draw_labels = true;
  std::string camera_name;
  std::string rule_name;
  std::string timestamp_text;
  double font_scale = 0.4;
  int line_thickness = 2;
};

// Draws normalized boxes and an optional top-left info banner (camera | rule |
// timestamp) onto a CV_8UC3 frame.
void render_overlay(cv::Mat& bgr, const std::vector<OverlayBox>& boxes,
                    const OverlayOptions& options);

// Builds overlay boxes from a tracker snapshot (label: "<class> #<id>").
std::vector<OverlayBox> overlay_boxes_from_tracks(
    const std::vector<sentinel::track::Track>& tracks);

// Evidence-stage evidence image: applies evidence privacy masks (opaque black)
// and overlays onto a copy of `source_bgr`.
cv::Mat render_evidence_frame(const cv::Mat& source_bgr, const std::vector<OverlayBox>& boxes,
                              const std::vector<vision::PrivacyMaskDefinition>& masks,
                              const OverlayOptions& options);

struct EncodedJpeg {
  bool ok = false;
  std::vector<std::uint8_t> bytes;
};

// Encodes a BGR frame as JPEG (OpenCV imgcodecs). quality is clamped to 1..100.
EncodedJpeg encode_jpeg(const cv::Mat& bgr, int quality = 82);

// Decodes JPEG bytes back into a 3-channel BGR frame; empty Mat on failure.
// The string_view overload accepts binary JPEG data already stored in
// std::string (e.g. ClipFrame::jpeg).
cv::Mat decode_jpeg(const std::vector<std::uint8_t>& bytes);
cv::Mat decode_jpeg(std::string_view bytes);

}  // namespace sentinel::evidence
