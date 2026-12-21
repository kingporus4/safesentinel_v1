#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <string_view>

#include "core/result.hpp"
#include "evidence/clip_encoder.hpp"
#include "rules/rule_evaluator.hpp"
#include "verify/verifier.hpp"
#include "vision/detection.hpp"

// RuleContext is intentionally opaque until Phase 3. Provide a placeholder
// definition so the evaluator contract can be instantiated in this test.
namespace sentinel::rules {
struct RuleContext {};
}  // namespace sentinel::rules

namespace {

using namespace sentinel;

class DummyVerifier final : public verify::IVerifier {
 public:
  verify::VerificationResult verify(const verify::VerificationRequest& request) override {
    return verify::VerificationResult{verify::Verdict::confirm, "mock " + request.rule_name, 0.9};
  }
};

class DummyClipEncoder final : public evidence::ClipEncoder {
 public:
  [[nodiscard]] std::string_view codec_name() const noexcept override { return "mock_h264"; }
  [[nodiscard]] core::Result<std::filesystem::path> encode(
      const evidence::ClipEncodeRequest& request) override {
    return request.output_path;
  }
};

class DummyRuleEvaluator final : public rules::RuleEvaluator {
 public:
  [[nodiscard]] std::string_view type() const noexcept override { return "zone_presence"; }
  [[nodiscard]] rules::RuleSignal evaluate(const rules::RuleContext&) const override {
    rules::RuleSignal signal;
    signal.matched = true;
    signal.subject_key = "track:7";
    signal.metrics["dwell_s"] = 3.5;
    signal.reason = "inside zone";
    return signal;
  }
};

TEST(InterfaceContracts, VerifierContract) {
  DummyVerifier verifier;
  verify::VerificationRequest request;
  request.event_id = "evt_1";
  request.rule_name = "zone_presence";
  const auto result = verifier.verify(request);
  EXPECT_EQ(result.verdict, verify::Verdict::confirm);
  EXPECT_EQ(result.reason, "mock zone_presence");
  EXPECT_DOUBLE_EQ(result.confidence, 0.9);
  EXPECT_EQ(verify::to_string(verify::Verdict::reject), "reject");
}

TEST(InterfaceContracts, ClipEncoderContract) {
  DummyClipEncoder encoder;
  EXPECT_EQ(encoder.codec_name(), "mock_h264");
  evidence::ClipEncodeRequest request;
  request.output_path = std::filesystem::path("event_1.mp4");
  request.frames.push_back(evidence::ClipFrame{"jpeg-bytes", 1'700'000'000'000});
  request.fps = 5;
  const auto result = encoder.encode(request);
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result.value(), std::filesystem::path("event_1.mp4"));
}

TEST(InterfaceContracts, ClipEncoderPropagatesErrors) {
  class FailingEncoder final : public evidence::ClipEncoder {
   public:
    [[nodiscard]] std::string_view codec_name() const noexcept override { return "none"; }
    [[nodiscard]] core::Result<std::filesystem::path> encode(
        const evidence::ClipEncodeRequest&) override {
      return core::Result<std::filesystem::path>::failure(
          core::ErrorCode::resource_exhausted, "encoder unavailable");
    }
  };
  FailingEncoder encoder;
  const auto result = encoder.encode(evidence::ClipEncodeRequest{});
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, core::ErrorCode::resource_exhausted);
}

TEST(InterfaceContracts, RuleEvaluatorContract) {
  DummyRuleEvaluator evaluator;
  EXPECT_EQ(evaluator.type(), "zone_presence");
  const rules::RuleContext context;
  const auto signal = evaluator.evaluate(context);
  EXPECT_TRUE(signal.matched);
  EXPECT_EQ(signal.subject_key, "track:7");
  EXPECT_DOUBLE_EQ(signal.metrics.at("dwell_s").get<double>(), 3.5);
  EXPECT_EQ(signal.reason, "inside zone");
}

TEST(InterfaceContracts, DetectionDefaults) {
  vision::Detection detection;
  EXPECT_EQ(detection.class_id, -1);
  EXPECT_TRUE(detection.class_name.empty());
  EXPECT_FLOAT_EQ(detection.score, 0.0F);
  EXPECT_FLOAT_EQ(detection.anchor_x, 0.0F);
  EXPECT_FLOAT_EQ(detection.anchor_y, 0.0F);
}

}  // namespace
