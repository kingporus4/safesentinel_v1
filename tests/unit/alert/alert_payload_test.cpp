#include "alert/alert_payload.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "store/event_repo.hpp"

using nlohmann::json;
using sentinel::alert::AlertPurpose;
using sentinel::alert::base64_encode;
using sentinel::alert::build_event_payload;
using sentinel::alert::build_idempotency_key;
using sentinel::alert::build_multipart_body;
using sentinel::alert::build_webhook_signature;
using sentinel::alert::default_alert_message;
using sentinel::alert::MultipartFile;
using sentinel::alert::render_alert_template;
using sentinel::alert::TemplateContext;
using sentinel::alert::truncate_utf8;
using sentinel::store::EventRecord;

namespace {

EventRecord make_event(std::string severity = "high") {
  EventRecord event;
  event.id = "evt_01J9Z6Q3K8YV2D4R5T7M9X1B3C";
  event.camera_id = "yard_cam_04";
  event.zone_id = "loading_bay_2";
  event.rule_id = "r_after_hours_bay2";
  event.rule_name = "After-hours intrusion in Loading Bay 2";
  event.rule_type = "zone_presence";
  event.severity = std::move(severity);
  event.event_state = "active";
  event.operator_status = "unreviewed";
  event.score = 0.94;
  event.reason = "person inside loading_bay_2 for 4.2s";
  event.started_at_utc = "2026-12-20T21:14:03.212Z";
  event.started_at_local = "2026-12-21T02:44:03.212+05:30";
  event.subjects_json = R"([{"track_id":183,"class":"person"}])";
  event.metrics_json = R"({"dwell_seconds":4.2,"zone_id":"loading_bay_2"})";
  event.snapshot_path = "snapshots/2026/12/21/evt_01J9Z6Q3K8YV2D4R5T7M9X1B3C.jpg";
  event.clip_path = "clips/2026/12/21/evt_01J9Z6Q3K8YV2D4R5T7M9X1B3C.mp4";
  event.clip_status = "ready";
  event.model_id = "dfine_nano_coco_v1";
  event.config_version = 14;
  event.notified = true;
  event.created_at_utc = event.started_at_utc;
  event.updated_at_utc = event.started_at_utc;
  return event;
}

}  // namespace

TEST(AlertPayloadTest, RendersTemplatePlaceholdersAndKeepsUnknownOnes) {
  const EventRecord event = make_event();
  TemplateContext context{"North Logistics Yard", "Asia/Kolkata", &event, AlertPurpose::alert};
  const std::string rendered = render_alert_template(
      "[{severity}] {rule} @ {camera} ({site}) zone={zone} score={score} at {local_time} "
      "reason={reason} metrics=[{metrics_summary}] event={event_id} unknown={nope}",
      context);
  EXPECT_NE(rendered.find("[high] After-hours intrusion in Loading Bay 2 @ yard_cam_04 "
                          "(North Logistics Yard) zone=loading_bay_2"),
            std::string::npos)
      << rendered;
  EXPECT_NE(rendered.find("2026-12-21T02:44:03.212+05:30"), std::string::npos) << rendered;
  EXPECT_NE(rendered.find("person inside loading_bay_2 for 4.2s"), std::string::npos);
  EXPECT_NE(rendered.find("dwell_seconds=4.2, zone_id=loading_bay_2"), std::string::npos)
      << rendered;
  EXPECT_NE(rendered.find("event=evt_01J9Z6Q3K8YV2D4R5T7M9X1B3C"), std::string::npos);
  EXPECT_NE(rendered.find("unknown={nope}"), std::string::npos) << rendered;
}

TEST(AlertPayloadTest, DefaultMessagesCoverAllPurposes) {
  EventRecord event = make_event();
  event.closed_at_utc = "2026-12-20T21:14:20.000Z";
  const TemplateContext alert_ctx{"North Logistics Yard", "Asia/Kolkata", &event,
                                  AlertPurpose::alert};
  const std::string alert_text = default_alert_message(alert_ctx);
  EXPECT_NE(alert_text.find("[high] After-hours intrusion in Loading Bay 2 at yard_cam_04"),
            std::string::npos);
  EXPECT_NE(alert_text.find("2026-12-21T02:44:03.212+05:30"), std::string::npos);
  EXPECT_NE(alert_text.find("Event: evt_01J9Z6Q3K8YV2D4R5T7M9X1B3C"), std::string::npos);

  const TemplateContext clip_ctx{"North Logistics Yard", "Asia/Kolkata", &event,
                                 AlertPurpose::clip_ready};
  EXPECT_NE(default_alert_message(clip_ctx).find("Clip ready:"), std::string::npos);
  const TemplateContext closed_ctx{"North Logistics Yard", "Asia/Kolkata", &event,
                                   AlertPurpose::event_closed};
  const std::string closed_text = default_alert_message(closed_ctx);
  EXPECT_NE(closed_text.find("Event closed:"), std::string::npos);
  EXPECT_NE(closed_text.find("2026-12-20T21:14:20.000Z"), std::string::npos);
}

TEST(AlertPayloadTest, BuildsIdempotencyKeys) {
  EXPECT_EQ(build_idempotency_key("evt_1", "telegram_security", AlertPurpose::alert),
            "evt_1:telegram_security:alert");
  EXPECT_EQ(build_idempotency_key("evt_1", "webhook_erp", AlertPurpose::clip_ready),
            "evt_1:webhook_erp:clip_ready");
  EXPECT_EQ(build_idempotency_key("evt_1", "telegram_security", AlertPurpose::event_closed),
            "evt_1:telegram_security:event_closed");
}

TEST(AlertPayloadTest, BuildsEventJsonPayload) {
  const EventRecord event = make_event();
  const json payload = build_event_payload(event, "North Logistics Yard", AlertPurpose::alert,
                                           "https://sentinel.example.test/", "SlNQR0RBVEE=");
  EXPECT_EQ(payload.at("schema_version"), "1.0");
  EXPECT_EQ(payload.at("event_id"), event.id);
  EXPECT_EQ(payload.at("purpose"), "alert");
  EXPECT_EQ(payload.at("site"), "North Logistics Yard");
  EXPECT_EQ(payload.at("camera_id"), "yard_cam_04");
  EXPECT_EQ(payload.at("zone_id"), "loading_bay_2");
  EXPECT_EQ(payload.at("rule_id"), "r_after_hours_bay2");
  EXPECT_EQ(payload.at("severity"), "high");
  EXPECT_DOUBLE_EQ(payload.at("score").get<double>(), 0.94);
  EXPECT_EQ(payload.at("started_at_utc"), "2026-12-20T21:14:03.212Z");
  EXPECT_EQ(payload.at("started_at_local"), "2026-12-21T02:44:03.212+05:30");
  EXPECT_TRUE(payload.at("closed_at_utc").is_null());
  EXPECT_EQ(payload.at("event_state"), "active");
  ASSERT_TRUE(payload.at("subjects").is_array());
  EXPECT_EQ(payload.at("subjects").at(0).at("class"), "person");
  EXPECT_DOUBLE_EQ(payload.at("metrics").at("dwell_seconds").get<double>(), 4.2);
  const json& evidence = payload.at("evidence");
  EXPECT_EQ(evidence.at("snapshot"), *event.snapshot_path);
  EXPECT_EQ(evidence.at("clip"), *event.clip_path);
  EXPECT_EQ(evidence.at("clip_status"), "ready");
  EXPECT_EQ(evidence.at("snapshot_url"),
            "https://sentinel.example.test/snapshots/2026/12/21/evt_01J9Z6Q3K8YV2D4R5T7M9X1B3C.jpg");
  EXPECT_EQ(evidence.at("clip_url"),
            "https://sentinel.example.test/clips/2026/12/21/evt_01J9Z6Q3K8YV2D4R5T7M9X1B3C.mp4");
  EXPECT_EQ(evidence.at("snapshot_base64"), "SlNQR0RBVEE=");
  EXPECT_EQ(payload.at("model_id"), "dfine_nano_coco_v1");
  EXPECT_EQ(payload.at("config_version"), 14);
  EXPECT_TRUE(payload.at("notified").get<bool>());
  EXPECT_TRUE(payload.at("verification").is_null());

  // Without public_base_url, no URL fields are added; missing snapshot omits base64.
  EventRecord minimal = make_event("low");
  minimal.snapshot_path.reset();
  minimal.clip_path.reset();
  minimal.subjects_json.reset();
  minimal.metrics_json.reset();
  const json plain = build_event_payload(minimal, "Site", AlertPurpose::clip_ready);
  EXPECT_FALSE(plain.at("evidence").contains("snapshot_url"));
  EXPECT_FALSE(plain.at("evidence").contains("clip_url"));
  EXPECT_FALSE(plain.at("evidence").contains("snapshot_base64"));
  EXPECT_TRUE(plain.at("evidence").at("snapshot").is_null());
  EXPECT_TRUE(plain.at("subjects").empty());
  EXPECT_TRUE(plain.at("metrics").empty());
  EXPECT_EQ(plain.at("purpose"), "clip_ready");
}

TEST(AlertPayloadTest, Base64EncodesWithPadding) {
  EXPECT_EQ(base64_encode(""), "");
  EXPECT_EQ(base64_encode("f"), "Zg==");
  EXPECT_EQ(base64_encode("fo"), "Zm8=");
  EXPECT_EQ(base64_encode("foo"), "Zm9v");
  EXPECT_EQ(base64_encode("hello"), "aGVsbG8=");
  EXPECT_EQ(base64_encode(std::string("\x00\xFF\x10", 3)), "AP8Q");
}

TEST(AlertPayloadTest, SignsWebhookBodyWithHmacSha256) {
  // Known vector: HMAC-SHA256("secret", "1700000000.{\"a\":1}").
  EXPECT_EQ(build_webhook_signature("secret", "1700000000", R"({"a":1})"),
            "49f24e537407743fa4a0242bb63b94b9a47ee99cbbe071ccd8a22550ae411686");
}

TEST(AlertPayloadTest, BuildsMultipartBody) {
  MultipartFile file{"photo", "evt_1.jpg", "image/jpeg", "JPEGDATA"};
  const std::string body = build_multipart_body(
      "BOUND", {{"chat_id", "-1001"}, {"caption", "hello"}}, &file);
  const std::string expected =
      "--BOUND\r\n"
      "Content-Disposition: form-data; name=\"chat_id\"\r\n\r\n"
      "-1001\r\n"
      "--BOUND\r\n"
      "Content-Disposition: form-data; name=\"caption\"\r\n\r\n"
      "hello\r\n"
      "--BOUND\r\n"
      "Content-Disposition: form-data; name=\"photo\"; filename=\"evt_1.jpg\"\r\n"
      "Content-Type: image/jpeg\r\n\r\n"
      "JPEGDATA\r\n"
      "--BOUND--\r\n";
  EXPECT_EQ(body, expected);

  const std::string fields_only = build_multipart_body("B", {{"chat_id", "1"}}, nullptr);
  EXPECT_EQ(fields_only,
            "--B\r\nContent-Disposition: form-data; name=\"chat_id\"\r\n\r\n1\r\n--B--\r\n");
  const std::string boundary = sentinel::alert::make_multipart_boundary();
  EXPECT_EQ(boundary.rfind("----SafeSentinelBoundary", 0), 0U);
  EXPECT_GT(boundary.size(), 26U);
}

TEST(AlertPayloadTest, TruncatesUtf8OnCodePointBoundaries) {
  EXPECT_EQ(truncate_utf8("hello", 10), "hello");
  EXPECT_EQ(truncate_utf8("hello", 3), "hel");
  // "a" + U+00E9 (2 bytes) + "b": a 2-byte cut would split U+00E9.
  const std::string text = "a\xC3\xA9"
                           "b";
  EXPECT_EQ(truncate_utf8(text, 2), "a");
  EXPECT_EQ(truncate_utf8(text, 3), "a\xC3\xA9");
}
