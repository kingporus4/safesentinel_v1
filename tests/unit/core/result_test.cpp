#include "core/result.hpp"

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <utility>

namespace sentinel::core {
namespace {

TEST(ResultTest, ErrorCodeToStringCoversAllValues) {
  EXPECT_EQ(to_string(ErrorCode::ok), "ok");
  EXPECT_EQ(to_string(ErrorCode::invalid_argument), "invalid_argument");
  EXPECT_EQ(to_string(ErrorCode::not_found), "not_found");
  EXPECT_EQ(to_string(ErrorCode::not_implemented), "not_implemented");
  EXPECT_EQ(to_string(ErrorCode::io_error), "io_error");
  EXPECT_EQ(to_string(ErrorCode::parse_error), "parse_error");
  EXPECT_EQ(to_string(ErrorCode::validation_error), "validation_error");
  EXPECT_EQ(to_string(ErrorCode::crypto_error), "crypto_error");
  EXPECT_EQ(to_string(ErrorCode::db_error), "db_error");
  EXPECT_EQ(to_string(ErrorCode::timeout), "timeout");
  EXPECT_EQ(to_string(ErrorCode::cancelled), "cancelled");
  EXPECT_EQ(to_string(ErrorCode::resource_exhausted), "resource_exhausted");
  EXPECT_EQ(to_string(ErrorCode::internal_error), "internal_error");
}

TEST(ResultTest, ErrorDescribeIncludesContextWhenPresent) {
  const Error plain{ErrorCode::io_error, "cannot open file", ""};
  EXPECT_EQ(plain.describe(), "io_error: cannot open file");

  const Error contextual{ErrorCode::validation_error, "bad polygon", "cameras[0].zones[1].polygon"};
  EXPECT_EQ(contextual.describe(), "validation_error: bad polygon (cameras[0].zones[1].polygon)");
}

TEST(ResultTest, StatusOkAndError) {
  const Status ok = Status::success();
  EXPECT_TRUE(ok.ok());
  EXPECT_TRUE(static_cast<bool>(ok));
  EXPECT_THROW((void)ok.error(), std::logic_error);

  const Status failed = Status::error(ErrorCode::timeout, "timed out");
  EXPECT_FALSE(failed.ok());
  EXPECT_FALSE(static_cast<bool>(failed));
  EXPECT_EQ(failed.error().code, ErrorCode::timeout);
  EXPECT_EQ(failed.error().message, "timed out");
  EXPECT_NO_THROW(static_cast<void>(failed.error()));
}

TEST(ResultTest, ResultHoldsValueOrError) {
  Result<int> good(42);
  EXPECT_TRUE(good.ok());
  EXPECT_EQ(good.value(), 42);
  EXPECT_EQ(*good, 42);
  EXPECT_THROW((void)good.error(), std::logic_error);

  Result<int> bad = Result<int>::failure(ErrorCode::not_found, "missing");
  EXPECT_FALSE(bad.ok());
  EXPECT_THROW((void)bad.value(), std::logic_error);
  EXPECT_THROW((void)*bad, std::logic_error);
  EXPECT_EQ(bad.error().code, ErrorCode::not_found);
  EXPECT_EQ(bad.error().message, "missing");
}

TEST(ResultTest, SupportsMoveOnlyValues) {
  Result<std::unique_ptr<int>> result(std::make_unique<int>(7));
  ASSERT_TRUE(result.ok());
  std::unique_ptr<int> moved = std::move(result).value();
  ASSERT_NE(moved, nullptr);
  EXPECT_EQ(*moved, 7);
}

TEST(ResultTest, FailureHelperPopulatesError) {
  const auto failed = Result<std::string>::failure(ErrorCode::parse_error, "bad json", "$.site");
  ASSERT_FALSE(failed.ok());
  EXPECT_EQ(failed.error().code, ErrorCode::parse_error);
  EXPECT_EQ(failed.error().message, "bad json");
  EXPECT_EQ(failed.error().context, "$.site");
}

}  // namespace
}  // namespace sentinel::core
