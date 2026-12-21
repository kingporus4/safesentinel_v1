#include "evidence/atomic_file.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

using sentinel::core::ErrorCode;
using sentinel::evidence::atomic_replace_file;
using sentinel::evidence::ensure_parent_directory;
using sentinel::evidence::write_file_atomic;

class TempDir {
 public:
  explicit TempDir(const std::string& tag) {
    std::random_device device;
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() / ("sentinel_" + tag + "_" +
                                                      std::to_string(stamp) + "_" +
                                                      std::to_string(device()));
    std::filesystem::create_directories(path_);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

std::vector<std::uint8_t> bytes_from(std::string_view text) {
  std::vector<std::uint8_t> out;
  out.reserve(text.size());
  for (const char ch : text) {
    out.push_back(static_cast<std::uint8_t>(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string read_text(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

std::vector<std::uint8_t> read_bytes(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(stream),
                                   std::istreambuf_iterator<char>());
}

}  // namespace

TEST(AtomicFileTest, WriteCreatesParentDirectoriesAndWritesExactBytes) {
  const TempDir dir("atomic");
  const std::filesystem::path final_path = dir.path() / "nested" / "deeper" / "file.bin";
  const std::vector<std::uint8_t> payload{0x00, 0xFF, 0x10, 0x00, 0x7F, 0x42};

  const auto status = write_file_atomic(final_path, payload);
  ASSERT_TRUE(status) << status.error().describe();
  ASSERT_TRUE(std::filesystem::exists(final_path));
  EXPECT_EQ(read_bytes(final_path), payload);
  EXPECT_FALSE(std::filesystem::exists(final_path.string() + ".tmp"));
}

TEST(AtomicFileTest, WriteReplacesExistingContent) {
  const TempDir dir("atomic");
  const std::filesystem::path final_path = dir.path() / "clip.bin";

  ASSERT_TRUE(write_file_atomic(final_path, bytes_from("first version - longer content")));
  EXPECT_EQ(read_text(final_path), "first version - longer content");

  ASSERT_TRUE(write_file_atomic(final_path, bytes_from("v2")));
  EXPECT_EQ(read_text(final_path), "v2");
  EXPECT_FALSE(std::filesystem::exists(final_path.string() + ".tmp"));
}

TEST(AtomicFileTest, WriteHandlesEmptyPayload) {
  const TempDir dir("atomic");
  const std::filesystem::path final_path = dir.path() / "empty.bin";
  const auto status = write_file_atomic(final_path, {});
  ASSERT_TRUE(status) << status.error().describe();
  ASSERT_TRUE(std::filesystem::exists(final_path));
  EXPECT_EQ(std::filesystem::file_size(final_path), 0U);
}

TEST(AtomicFileTest, EnsureParentDirectoryAcceptsExistingAndNestedPaths) {
  const TempDir dir("atomic");
  const std::filesystem::path nested = dir.path() / "a" / "b" / "c";
  EXPECT_TRUE(ensure_parent_directory(nested / "file.bin"));
  EXPECT_TRUE(std::filesystem::is_directory(nested));
  // Calling again on an existing directory succeeds.
  EXPECT_TRUE(ensure_parent_directory(nested / "other.bin"));
}

TEST(AtomicFileTest, EnsureParentDirectoryReportsFailureWhenParentIsAFile) {
  const TempDir dir("atomic");
  const std::filesystem::path blocker = dir.path() / "plain";
  ASSERT_TRUE(write_file_atomic(blocker, bytes_from("file")));
  const auto status = ensure_parent_directory(blocker / "child.bin");
  ASSERT_FALSE(status);
  EXPECT_EQ(status.error().code, ErrorCode::io_error);
}

TEST(AtomicFileTest, AtomicReplaceMovesTempIntoPlaceOverExistingFile) {
  const TempDir dir("atomic");
  const std::filesystem::path final_path = dir.path() / "target" / "final.bin";
  const std::filesystem::path temp_path = dir.path() / "staging.tmp";
  ASSERT_TRUE(std::filesystem::create_directories(final_path.parent_path()));
  {
    std::ofstream stream(temp_path, std::ios::binary);
    stream << "new content";
  }
  {
    std::ofstream stream(final_path, std::ios::binary);
    stream << "old content that is longer";
  }

  const auto status = atomic_replace_file(temp_path, final_path);
  ASSERT_TRUE(status) << status.error().describe();
  EXPECT_EQ(read_text(final_path), "new content");
  EXPECT_FALSE(std::filesystem::exists(temp_path));
}

TEST(AtomicFileTest, AtomicReplaceFailsWhenTempIsMissing) {
  const TempDir dir("atomic");
  const std::filesystem::path final_path = dir.path() / "final.bin";
  ASSERT_TRUE(write_file_atomic(final_path, bytes_from("keep me")));

  const auto status = atomic_replace_file(dir.path() / "missing.tmp", final_path);
  ASSERT_FALSE(status);
  EXPECT_EQ(status.error().code, ErrorCode::io_error);
  EXPECT_EQ(read_text(final_path), "keep me");
}

TEST(AtomicFileTest, WriteFailsAndCleansUpWhenDestinationIsADirectory) {
  const TempDir dir("atomic");
  const std::filesystem::path final_path = dir.path() / "occupied";
  ASSERT_TRUE(std::filesystem::create_directories(final_path));

  const auto status = write_file_atomic(final_path, bytes_from("data"));
  ASSERT_FALSE(status);
  EXPECT_EQ(status.error().code, ErrorCode::io_error);
  EXPECT_FALSE(std::filesystem::exists(final_path.string() + ".tmp"));
  EXPECT_TRUE(std::filesystem::is_directory(final_path));
}
