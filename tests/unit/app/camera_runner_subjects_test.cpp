#include "app/camera_runner.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "rules/rule_engine.hpp"
#include "track/tracker.hpp"

namespace {

using sentinel::app::format_event_subjects_json;
using sentinel::rules::RuleEvent;
using sentinel::track::Track;
using sentinel::track::TrackState;
using sentinel::track::ZoneDwell;

TEST(CameraRunnerSubjectsTest, SerializesPlainSubjectMetadataForEvents) {
  Track person;
  person.id = 12;
  person.state = TrackState::confirmed;
  person.class_name = "person";
  person.confidence_ema = 0.85F;
  person.anchor_x = 0.4F;
  person.anchor_y = 0.7F;
  person.speed_norm = 0.03F;
  ZoneDwell dwell;
  dwell.inside = true;
  dwell.dwell_seconds = 4.5;
  person.zone_dwell["bay"] = dwell;

  RuleEvent event;
  event.track_ids = {12};
  event.zone_id = "bay";
  const nlohmann::json subjects =
      nlohmann::json::parse(format_event_subjects_json({person}, event));
  ASSERT_TRUE(subjects.is_array());
  ASSERT_EQ(subjects.size(), 1U);
  const nlohmann::json& subject = subjects[0];
  EXPECT_EQ(subject.at("track_id"), 12);
  EXPECT_EQ(subject.at("class"), "person");
  EXPECT_EQ(subject.at("class_name"), "person");
  EXPECT_NEAR(subject.at("confidence").get<double>(), 0.85, 1e-5);
  EXPECT_NEAR(subject.at("speed_norm").get<double>(), 0.03, 1e-5);
  EXPECT_NEAR(subject.at("dwell_seconds").get<double>(), 4.5, 1e-9);
  EXPECT_TRUE(subject.at("inside").get<bool>());
}

TEST(CameraRunnerSubjectsTest, PairEventsIncludeBothTracksAndEmptyWhenNoIds) {
  Track person;
  person.id = 1;
  person.state = TrackState::confirmed;
  person.class_name = "person";
  Track truck;
  truck.id = 2;
  truck.state = TrackState::confirmed;
  truck.class_name = "truck";

  RuleEvent pair_event;
  pair_event.track_ids = {1};
  pair_event.metrics = nlohmann::json{{"pair_track_ids", nlohmann::json::array({1, 2})}};
  const nlohmann::json subjects =
      nlohmann::json::parse(format_event_subjects_json({person, truck}, pair_event));
  ASSERT_EQ(subjects.size(), 2U);
  EXPECT_EQ(subjects[0].at("track_id"), 1);
  EXPECT_EQ(subjects[1].at("track_id"), 2);
  EXPECT_EQ(subjects[1].at("class_name"), "truck");

  RuleEvent zone_event;
  zone_event.zone_id = "bay";
  EXPECT_EQ(format_event_subjects_json({person, truck}, zone_event), "[]");
}

}  // namespace
