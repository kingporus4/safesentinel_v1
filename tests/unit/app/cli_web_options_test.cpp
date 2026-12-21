#include "app/cli.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "core/result.hpp"

using sentinel::app::parse_cli;

TEST(CliWebOptionsTest, ParsesBindAddressAndDefaults) {
  const auto defaults = parse_cli({});
  ASSERT_TRUE(defaults.ok());
  EXPECT_EQ(defaults.value().bind_address, "0.0.0.0");
  EXPECT_EQ(defaults.value().port, 8080);

  const auto explicit_address = parse_cli({"--bind", "127.0.0.1", "--port", "9090"});
  ASSERT_TRUE(explicit_address.ok());
  EXPECT_EQ(explicit_address.value().bind_address, "127.0.0.1");
  EXPECT_EQ(explicit_address.value().port, 9090);

  const auto inline_address = parse_cli({"--bind=::1"});
  ASSERT_TRUE(inline_address.ok());
  EXPECT_EQ(inline_address.value().bind_address, "::1");

  const auto missing_value = parse_cli({"--bind"});
  ASSERT_FALSE(missing_value.ok());
  const auto bad_address = parse_cli({"--bind", "bad address"});
  ASSERT_FALSE(bad_address.ok());
  const auto empty_value = parse_cli({"--bind="});
  ASSERT_FALSE(empty_value.ok());
}
