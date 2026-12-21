#include "media/error_classifier.hpp"

#include <gtest/gtest.h>

using sentinel::media::ChildEventKind;
using sentinel::media::classify_child_line;

TEST(ErrorClassifierTest, ParsesStructuredEvents) {
  auto auth = classify_child_line("SMEDIA event=auth message=method DESCRIBE failed: 401");
  EXPECT_EQ(auth.kind, ChildEventKind::auth_error);
  EXPECT_EQ(auth.message, "method DESCRIBE failed: 401");

  auto decode = classify_child_line("SMEDIA event=decode_error message=invalid nal unit");
  EXPECT_EQ(decode.kind, ChildEventKind::decode_error);
  EXPECT_EQ(decode.message, "invalid nal unit");

  auto fatal = classify_child_line("SMEDIA event=fatal message=decoder unavailable");
  EXPECT_EQ(fatal.kind, ChildEventKind::fatal_error);

  auto info = classify_child_line("  SMEDIA event=connected message=stream open  \r\n");
  EXPECT_EQ(info.kind, ChildEventKind::info);
  EXPECT_EQ(info.message, "stream open");
}

TEST(ErrorClassifierTest, HandlesMissingMessageAndUnknownEvents) {
  auto no_message = classify_child_line("SMEDIA event=fatal");
  EXPECT_EQ(no_message.kind, ChildEventKind::fatal_error);

  auto unknown = classify_child_line("SMEDIA event=whatever message=text");
  EXPECT_EQ(unknown.kind, ChildEventKind::ignored);

  auto empty = classify_child_line("   \t ");
  EXPECT_EQ(empty.kind, ChildEventKind::ignored);
}

TEST(ErrorClassifierTest, ClassifiesRawAuthFailureLines) {
  EXPECT_EQ(classify_child_line("method DESCRIBE failed: 401 Unauthorized").kind,
            ChildEventKind::auth_error);
  EXPECT_EQ(classify_child_line("Server returned 403 Forbidden").kind,
            ChildEventKind::auth_error);
  EXPECT_EQ(classify_child_line("rtsp: 403 Forbidden response").kind,
            ChildEventKind::auth_error);
}

TEST(ErrorClassifierTest, IgnoresUnrelatedNoise) {
  EXPECT_EQ(classify_child_line("Connection refused").kind, ChildEventKind::ignored);
  EXPECT_EQ(classify_child_line("SMEDIA event=log message=non-zero reserved").kind,
            ChildEventKind::ignored);
  EXPECT_EQ(classify_child_line("401 redirect to login page").kind, ChildEventKind::ignored);
}
