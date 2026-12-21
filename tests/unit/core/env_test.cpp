#include "core/env.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <optional>
#include <string>

namespace {

void set_test_env(const char* name, const char* value) {
#ifdef _WIN32
  ASSERT_EQ(_putenv_s(name, value), 0);
#else
  ASSERT_EQ(setenv(name, value, 1), 0);
#endif
}

void unset_test_env(const char* name) {
#ifdef _WIN32
  ASSERT_EQ(_putenv_s(name, ""), 0);
#else
  ASSERT_EQ(unsetenv(name), 0);
#endif
}

class ScopedEnv {
 public:
  ScopedEnv(const char* name, const char* value) : name_(name) {
    if (value != nullptr) {
      set_test_env(name, value);
    } else {
      unset_test_env(name);
    }
  }
  ~ScopedEnv() { unset_test_env(name_); }
  ScopedEnv(const ScopedEnv&) = delete;
  ScopedEnv& operator=(const ScopedEnv&) = delete;

 private:
  const char* name_;
};

}  // namespace

TEST(EnvTest, ReadsSetVariable) {
  ScopedEnv scope("SENTINEL_TEST_ENV_READS", "rtsp://viewer:pass@127.0.0.1/live");
  const auto value = sentinel::core::read_env("SENTINEL_TEST_ENV_READS");
  ASSERT_TRUE(value.has_value());
  EXPECT_EQ(*value, "rtsp://viewer:pass@127.0.0.1/live");
}

TEST(EnvTest, ReturnsNulloptWhenUnset) {
  ScopedEnv scope("SENTINEL_TEST_ENV_UNSET", nullptr);
  EXPECT_FALSE(sentinel::core::read_env("SENTINEL_TEST_ENV_UNSET").has_value());
  EXPECT_FALSE(sentinel::core::read_env("").has_value());
}

TEST(EnvTest, DistinguishesEmptyValueFromUnset) {
  ScopedEnv scope("SENTINEL_TEST_ENV_EMPTY", "");
  const auto value = sentinel::core::read_env("SENTINEL_TEST_ENV_EMPTY");
#ifdef _WIN32
  // _putenv_s(name, "") removes the variable on Windows.
  EXPECT_FALSE(value.has_value());
#else
  ASSERT_TRUE(value.has_value());
  EXPECT_TRUE(value->empty());
#endif
}
