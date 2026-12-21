#include "media/child_process.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using sentinel::media::ChildProcess;
using sentinel::media::IoResult;

namespace {

std::string helper_path() { return SENTINEL_CHILD_TEST_HELPER; }

template <typename ReadFn>
std::string read_all(ReadFn&& read_fn, std::string_view stream_name) {
  std::string collected;
  std::uint8_t buffer[4096];
  for (;;) {
    std::size_t got = 0;
    const IoResult io = read_fn(buffer, sizeof(buffer), got, 2000);
    if (io == IoResult::data) {
      collected.append(reinterpret_cast<const char*>(buffer), got);
      continue;
    }
    if (io == IoResult::eof) {
      break;
    }
    if (io == IoResult::timeout) {
      ADD_FAILURE() << "timed out reading " << stream_name;
      break;
    }
    ADD_FAILURE() << "I/O error reading " << stream_name;
    break;
  }
  return collected;
}

std::string read_all_stdout(ChildProcess& child) {
  return read_all(
      [&child](std::uint8_t* buffer, std::size_t capacity, std::size_t& got, int timeout) {
        return child.read_stdout(buffer, capacity, got, timeout);
      },
      "stdout");
}

std::string read_all_stderr(ChildProcess& child) {
  return read_all(
      [&child](std::uint8_t* buffer, std::size_t capacity, std::size_t& got, int timeout) {
        return child.read_stderr(buffer, capacity, got, timeout);
      },
      "stderr");
}

long long elapsed_ms(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - start)
      .count();
}

}  // namespace

TEST(ChildProcessTest, EmitsStdoutAndExits) {
  ChildProcess child;
  std::string error;
  ASSERT_TRUE(child.start(helper_path(), {"emit", "hello world"}, error)) << error;
  EXPECT_TRUE(child.started());
  EXPECT_EQ(read_all_stdout(child), "hello world");
  int exit_code = -1;
  EXPECT_TRUE(child.wait_for_exit(2000, &exit_code));
  EXPECT_EQ(exit_code, 0);
  EXPECT_FALSE(child.alive());
  child.cleanup(0);
  EXPECT_FALSE(child.started());
}

TEST(ChildProcessTest, CapturesStderrSeparately) {
  ChildProcess child;
  std::string error;
  ASSERT_TRUE(child.start(helper_path(), {"stderr", "warn line\n"}, error)) << error;
  EXPECT_EQ(read_all_stderr(child), "warn line\n");
  EXPECT_TRUE(read_all_stdout(child).empty());
  int exit_code = -1;
  EXPECT_TRUE(child.wait_for_exit(2000, &exit_code));
  EXPECT_EQ(exit_code, 0);
}

TEST(ChildProcessTest, WritesStdinAndReadsEcho) {
  ChildProcess child;
  std::string error;
  ASSERT_TRUE(child.start(helper_path(), {"cat"}, error)) << error;
  ASSERT_TRUE(child.write_stdin("ping-pong", error)) << error;
  child.close_stdin();
  EXPECT_EQ(read_all_stdout(child), "ping-pong");
  int exit_code = -1;
  EXPECT_TRUE(child.wait_for_exit(2000, &exit_code));
  EXPECT_EQ(exit_code, 0);
  child.cleanup(0);
}

TEST(ChildProcessTest, ReportsExitCode) {
  ChildProcess child;
  std::string error;
  ASSERT_TRUE(child.start(helper_path(), {"exit", "7"}, error)) << error;
  int exit_code = -1;
  EXPECT_TRUE(child.wait_for_exit(2000, &exit_code));
  EXPECT_EQ(exit_code, 7);
  EXPECT_FALSE(child.alive());
  child.cleanup(0);
}

TEST(ChildProcessTest, ReadTimesOutWithoutBlocking) {
  ChildProcess child;
  std::string error;
  ASSERT_TRUE(child.start(helper_path(), {"sleep", "30000"}, error)) << error;
  const auto started = std::chrono::steady_clock::now();
  std::uint8_t buffer[16];
  std::size_t got = 123;
  EXPECT_EQ(child.read_stdout(buffer, sizeof(buffer), got, 60), IoResult::timeout);
  EXPECT_EQ(got, 0u);
  const long long elapsed = elapsed_ms(started);
  EXPECT_GE(elapsed, 40);
  EXPECT_LT(elapsed, 2000);
  EXPECT_TRUE(child.alive());
  child.cleanup(0);
  EXPECT_FALSE(child.started());
  EXPECT_FALSE(child.alive());
}

TEST(ChildProcessTest, CleanupClosesStdinAndLetsChildExit) {
  ChildProcess child;
  std::string error;
  ASSERT_TRUE(child.start(helper_path(), {"cat"}, error)) << error;
  const auto started = std::chrono::steady_clock::now();
  child.cleanup(2000);
  EXPECT_LT(elapsed_ms(started), 2000);
  EXPECT_FALSE(child.started());
  EXPECT_FALSE(child.alive());
}

TEST(ChildProcessTest, KillTerminatesRunningChild) {
  ChildProcess child;
  std::string error;
  ASSERT_TRUE(child.start(helper_path(), {"sleep", "30000"}, error)) << error;
  EXPECT_TRUE(child.alive());
  child.kill();
  int exit_code = 0;
  EXPECT_TRUE(child.wait_for_exit(3000, &exit_code));
  EXPECT_NE(exit_code, 0);
  EXPECT_FALSE(child.alive());
  child.cleanup(0);
}

TEST(ChildProcessTest, ReadsLargeOutputStream) {
  ChildProcess child;
  std::string error;
  constexpr std::size_t kTotal = 500000;
  ASSERT_TRUE(child.start(helper_path(), {"flood", "500000"}, error)) << error;
  const std::string collected = read_all_stdout(child);
  ASSERT_EQ(collected.size(), kTotal);
  bool pattern_ok = true;
  for (std::size_t i = 0; i < kTotal; ++i) {
    const auto expected = static_cast<std::uint8_t>(i % 251);
    if (static_cast<std::uint8_t>(collected[i]) != expected) {
      pattern_ok = false;
      break;
    }
  }
  EXPECT_TRUE(pattern_ok);
  int exit_code = -1;
  EXPECT_TRUE(child.wait_for_exit(2000, &exit_code));
  EXPECT_EQ(exit_code, 0);
  child.cleanup(0);
}

TEST(ChildProcessTest, FailsToStartMissingExecutable) {
  ChildProcess child;
  std::string error;
  EXPECT_FALSE(child.start("sentinel-helper-that-does-not-exist-xyz", {}, error));
  EXPECT_FALSE(error.empty());
  EXPECT_FALSE(child.started());
  EXPECT_FALSE(child.alive());
}

TEST(ChildProcessTest, RejectsSecondStartAndRestartsAfterCleanup) {
  ChildProcess child;
  std::string error;
  ASSERT_TRUE(child.start(helper_path(), {"sleep", "30000"}, error)) << error;
  EXPECT_FALSE(child.start(helper_path(), {"sleep", "30000"}, error));
  EXPECT_FALSE(error.empty());
  child.cleanup(0);
  error.clear();
  ASSERT_TRUE(child.start(helper_path(), {"emit", "again"}, error)) << error;
  EXPECT_EQ(read_all_stdout(child), "again");
  child.cleanup(0);
}

TEST(ChildProcessTest, DestructorTerminatesRunningChild) {
  const auto started = std::chrono::steady_clock::now();
  {
    ChildProcess child;
    std::string error;
    ASSERT_TRUE(child.start(helper_path(), {"sleep", "30000"}, error)) << error;
  }
  EXPECT_LT(elapsed_ms(started), 3000);
}

TEST(ChildProcessTest, DefaultMediaChildPathPointsAtSiblingExecutable) {
  const std::string path = sentinel::media::default_media_child_executable();
  ASSERT_FALSE(path.empty());
  const std::string filename = std::filesystem::path(path).filename().string();
#ifdef _WIN32
  EXPECT_EQ(filename, "sentinel-media-child.exe");
#else
  EXPECT_EQ(filename, "sentinel-media-child");
#endif
}
