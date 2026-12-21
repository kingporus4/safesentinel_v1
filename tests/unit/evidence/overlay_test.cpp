#include "evidence/overlay.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>

#include "track/tracker.hpp"
#include "vision/privacy_mask.hpp"

namespace {

using sentinel::evidence::decode_jpeg;
using sentinel::evidence::encode_jpeg;
using sentinel::evidence::OverlayBox;
using sentinel::evidence::OverlayOptions;
using sentinel::evidence::overlay_boxes_from_tracks;
using sentinel::evidence::render_evidence_frame;
using sentinel::evidence::render_overlay;
using sentinel::track::Track;
using sentinel::track::TrackState;
using sentinel::vision::PrivacyMaskDefinition;

const cv::Vec3b kBackground(50, 50, 50);
const cv::Vec3b kBoxColor(0, 230, 0);
const cv::Vec3b kHighlightColor(0, 120, 255);
const cv::Vec3b kBannerBackground(30, 30, 30);

cv::Mat make_frame(int width, int height) {
  return cv::Mat(height, width, CV_8UC3, cv::Scalar(50, 50, 50));
}

bool close_to(const cv::Vec3b& pixel, const cv::Vec3b& expected, int tolerance = 0) {
  return std::abs(static_cast<int>(pixel[0]) - static_cast<int>(expected[0])) <= tolerance &&
         std::abs(static_cast<int>(pixel[1]) - static_cast<int>(expected[1])) <= tolerance &&
         std::abs(static_cast<int>(pixel[2]) - static_cast<int>(expected[2])) <= tolerance;
}

int count_color_in_rows(const cv::Mat& frame, const cv::Vec3b& color, int row_begin, int row_end) {
  int count = 0;
  for (int y = row_begin; y <= row_end && y < frame.rows; ++y) {
    for (int x = 0; x < frame.cols; ++x) {
      if (frame.at<cv::Vec3b>(y, x) == color) {
        ++count;
      }
    }
  }
  return count;
}

int count_changed_pixels(const cv::Mat& a, const cv::Mat& b) {
  cv::Mat diff;
  cv::absdiff(a, b, diff);
  cv::Mat channels[3];
  cv::split(diff, channels);
  cv::Mat merged;
  cv::bitwise_or(channels[0], channels[1], merged);
  cv::bitwise_or(merged, channels[2], merged);
  return cv::countNonZero(merged);
}

Track make_track(std::uint64_t id, TrackState state, std::string class_name) {
  Track track;
  track.id = id;
  track.state = state;
  track.class_name = std::move(class_name);
  track.box = {0.1F, 0.2F, 0.5F, 0.8F};
  return track;
}

OverlayBox make_box(float x1, float y1, float x2, float y2, std::string label = {},
                    bool highlight = false) {
  OverlayBox box;
  box.x1 = x1;
  box.y1 = y1;
  box.x2 = x2;
  box.y2 = y2;
  box.label = std::move(label);
  box.highlight = highlight;
  return box;
}

PrivacyMaskDefinition make_mask(float x1, float y1, float x2, float y2, bool analysis,
                                bool evidence) {
  PrivacyMaskDefinition mask;
  mask.id = "mask";
  mask.polygon = {{x1, y1}, {x2, y1}, {x2, y2}, {x1, y2}};
  mask.exclude_from_analysis = analysis;
  mask.exclude_from_evidence = evidence;
  return mask;
}

}  // namespace

TEST(OverlayTest, BoxesFromTracksSkipRemovedTracksAndLabelEveryTrack) {
  const std::vector<Track> tracks{
      make_track(1, TrackState::tentative, "person"),
      make_track(7, TrackState::confirmed, "car"),
      make_track(3, TrackState::lost, "bicycle"),
      make_track(9, TrackState::removed, "truck"),
  };

  const std::vector<OverlayBox> boxes = overlay_boxes_from_tracks(tracks);
  ASSERT_EQ(boxes.size(), 3U);
  EXPECT_EQ(boxes[0].label, "person #1");
  EXPECT_FALSE(boxes[0].highlight);
  EXPECT_FLOAT_EQ(boxes[0].x1, 0.1F);
  EXPECT_FLOAT_EQ(boxes[0].y1, 0.2F);
  EXPECT_FLOAT_EQ(boxes[0].x2, 0.5F);
  EXPECT_FLOAT_EQ(boxes[0].y2, 0.8F);
  EXPECT_EQ(boxes[1].label, "car #7");
  EXPECT_TRUE(boxes[1].highlight);
  EXPECT_EQ(boxes[2].label, "bicycle #3");
  EXPECT_FALSE(boxes[2].highlight);
}

TEST(OverlayTest, DrawsNormalAndHighlightedBoxEdges) {
  cv::Mat frame = make_frame(160, 120);
  OverlayOptions options;
  options.draw_labels = false;
  render_overlay(frame, {make_box(0.25F, 0.25F, 0.75F, 0.75F)}, options);

  // Box pixel bounds: (40, 30) .. (120, 90); thickness 2 straddles the edges.
  EXPECT_GT(count_color_in_rows(frame, kBoxColor, 28, 32), 0);
  EXPECT_GT(count_color_in_rows(frame, kBoxColor, 88, 92), 0);
  EXPECT_TRUE(close_to(frame.at<cv::Vec3b>(60, 80), kBackground));
  EXPECT_TRUE(close_to(frame.at<cv::Vec3b>(10, 10), kBackground));

  cv::Mat highlighted = make_frame(160, 120);
  render_overlay(highlighted, {make_box(0.25F, 0.25F, 0.75F, 0.75F, {}, true)}, options);
  EXPECT_GT(count_color_in_rows(highlighted, kHighlightColor, 28, 32), 0);
  EXPECT_EQ(count_color_in_rows(highlighted, kBoxColor, 0, highlighted.rows - 1), 0);
}

TEST(OverlayTest, LabelsAreDrawnAboveTheBoxOnlyWhenEnabled) {
  const OverlayBox labelled = make_box(0.25F, 0.5F, 0.75F, 0.9F, "person #7");
  OverlayOptions labeled_options;
  labeled_options.draw_labels = true;
  cv::Mat with_labels = make_frame(200, 160);
  render_overlay(with_labels, {labelled}, labeled_options);

  OverlayOptions hidden_options;
  hidden_options.draw_labels = false;
  cv::Mat without_labels = make_frame(200, 160);
  render_overlay(without_labels, {labelled}, hidden_options);

  // Box top edge is at y = round(0.5 * 160) = 80; the label banner sits above it.
  EXPECT_GT(count_color_in_rows(with_labels, kBoxColor, 0, 77), 0);
  EXPECT_EQ(count_color_in_rows(without_labels, kBoxColor, 0, 77), 0);
  EXPECT_GT(count_changed_pixels(with_labels, without_labels), 0);

  // An empty label must not change the frame compared to labels disabled.
  cv::Mat empty_label = make_frame(200, 160);
  render_overlay(empty_label, {make_box(0.25F, 0.5F, 0.75F, 0.9F, "")}, labeled_options);
  EXPECT_EQ(count_changed_pixels(empty_label, without_labels), 0);
}

TEST(OverlayTest, DrawsInfoBannerWithCameraRuleAndTimestamp) {
  cv::Mat frame = make_frame(320, 120);
  OverlayOptions options;
  options.camera_name = "Front Gate";
  options.rule_name = "After-hours intrusion";
  options.timestamp_text = "2026-01-01 00:00:00";
  render_overlay(frame, {}, options);

  EXPECT_EQ(frame.at<cv::Vec3b>(4, 4), kBannerBackground);
  EXPECT_GT(count_color_in_rows(frame, cv::Vec3b(245, 245, 245), 0, 30), 0);
  EXPECT_TRUE(close_to(frame.at<cv::Vec3b>(110, 300), kBackground));
}

TEST(OverlayTest, LeavesFrameUntouchedWhenNothingToDraw) {
  cv::Mat frame = make_frame(160, 120);
  const cv::Mat original = frame.clone();
  render_overlay(frame, {}, OverlayOptions{});
  EXPECT_EQ(count_changed_pixels(frame, original), 0);
}

TEST(OverlayTest, ClampsOutOfRangeBoxesAndSkipsDegenerateOnes) {
  cv::Mat clamped = make_frame(100, 100);
  OverlayOptions options;
  options.draw_labels = false;
  render_overlay(clamped, {make_box(-1.0F, -1.0F, 2.0F, 2.0F)}, options);
  EXPECT_GT(count_color_in_rows(clamped, kBoxColor, 0, 2), 0);
  EXPECT_TRUE(close_to(clamped.at<cv::Vec3b>(50, 50), kBackground));

  cv::Mat degenerate = make_frame(100, 100);
  const cv::Mat original = degenerate.clone();
  render_overlay(degenerate,
                 {make_box(0.5F, 0.5F, 0.5F, 0.9F), make_box(0.8F, 0.2F, 0.2F, 0.8F)}, options);
  EXPECT_EQ(count_changed_pixels(degenerate, original), 0);
}

TEST(OverlayTest, RejectsInvalidFrames) {
  cv::Mat empty;
  EXPECT_THROW(render_overlay(empty, {}, OverlayOptions{}), std::invalid_argument);
  cv::Mat gray(10, 10, CV_8UC1);
  EXPECT_THROW(render_overlay(gray, {}, OverlayOptions{}), std::invalid_argument);
}

TEST(OverlayTest, EvidenceFrameAppliesEvidenceMasksOnlyAndKeepsSourceIntact) {
  const cv::Mat source = make_frame(100, 100);
  const std::vector<PrivacyMaskDefinition> masks{
      make_mask(0.0F, 0.0F, 0.1F, 0.1F, false, true),
      make_mask(0.4F, 0.4F, 0.6F, 0.6F, true, false),
  };
  OverlayOptions options;
  options.draw_labels = false;
  const cv::Mat rendered =
      render_evidence_frame(source, {make_box(0.0F, 0.5F, 0.5F, 1.0F)}, masks, options);

  ASSERT_EQ(rendered.size(), source.size());
  // Evidence-only mask is black, analysis-only mask is not applied.
  EXPECT_EQ(rendered.at<cv::Vec3b>(2, 2), cv::Vec3b(0, 0, 0));
  EXPECT_TRUE(close_to(rendered.at<cv::Vec3b>(25, 25), kBackground));
  EXPECT_TRUE(close_to(rendered.at<cv::Vec3b>(75, 25), kBackground));
  // Overlay box is burned into the copy.
  EXPECT_GT(count_color_in_rows(rendered, kBoxColor, 50, 52), 0);
  // Source frame is untouched.
  EXPECT_EQ(source.at<cv::Vec3b>(2, 2), kBackground);
  EXPECT_EQ(count_color_in_rows(source, kBoxColor, 0, source.rows - 1), 0);
}

TEST(OverlayTest, JpegRoundTripPreservesFrameGeometryAndColor) {
  const cv::Mat frame = make_frame(64, 48);
  const auto encoded = encode_jpeg(frame, 90);
  ASSERT_TRUE(encoded.ok);
  ASSERT_GE(encoded.bytes.size(), 4U);
  EXPECT_EQ(encoded.bytes[0], 0xFF);
  EXPECT_EQ(encoded.bytes[1], 0xD8);

  const cv::Mat decoded = decode_jpeg(encoded.bytes);
  ASSERT_FALSE(decoded.empty());
  EXPECT_EQ(decoded.cols, 64);
  EXPECT_EQ(decoded.rows, 48);
  EXPECT_EQ(decoded.type(), CV_8UC3);
  EXPECT_TRUE(close_to(decoded.at<cv::Vec3b>(24, 32), kBackground, 4));
}

TEST(OverlayTest, JpegQualityIsClampedAndAffectsSize) {
  cv::Mat gradient(120, 160, CV_8UC3);
  for (int y = 0; y < gradient.rows; ++y) {
    for (int x = 0; x < gradient.cols; ++x) {
      gradient.at<cv::Vec3b>(y, x) =
          cv::Vec3b(static_cast<unsigned char>((x * 3 + y) % 256),
                    static_cast<unsigned char>((x + y * 5) % 256),
                    static_cast<unsigned char>((x * 7 + y * 11) % 256));
    }
  }
  const auto low = encode_jpeg(gradient, 20);
  const auto high = encode_jpeg(gradient, 95);
  ASSERT_TRUE(low.ok);
  ASSERT_TRUE(high.ok);
  EXPECT_GT(high.bytes.size(), low.bytes.size());

  EXPECT_TRUE(encode_jpeg(gradient, 0).ok);
  EXPECT_TRUE(encode_jpeg(gradient, 500).ok);
}

TEST(OverlayTest, JpegHelpersRejectInvalidInput) {
  EXPECT_FALSE(encode_jpeg(cv::Mat{}, 82).ok);
  EXPECT_FALSE(encode_jpeg(cv::Mat(10, 10, CV_8UC1), 82).ok);
  EXPECT_TRUE(decode_jpeg(std::vector<std::uint8_t>{}).empty());
  EXPECT_TRUE(decode_jpeg(std::string_view{}).empty());
  EXPECT_TRUE(decode_jpeg(std::vector<std::uint8_t>{0x01, 0x02, 0x03}).empty());
}

TEST(OverlayTest, JpegDecoderAcceptsBinaryStringsWithEmbeddedNuls) {
  const cv::Mat frame = make_frame(32, 24);
  const auto encoded = encode_jpeg(frame, 85);
  ASSERT_TRUE(encoded.ok);
  const std::string stored(reinterpret_cast<const char*>(encoded.bytes.data()),
                           encoded.bytes.size());

  const cv::Mat decoded = decode_jpeg(std::string_view(stored));
  ASSERT_FALSE(decoded.empty());
  EXPECT_EQ(decoded.cols, 32);
  EXPECT_EQ(decoded.rows, 24);
}
