#include "api/zip_archive.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "core/result.hpp"

namespace {

using sentinel::api::build_zip;
using sentinel::api::read_zip;
using sentinel::api::ZipEntry;
using sentinel::core::ErrorCode;

}  // namespace

TEST(ZipArchiveTest, RoundTripsStoredEntriesIncludingBinaryData) {
  const std::string binary("\x00\xFF\x10\x00", 4);
  const std::vector<ZipEntry> entries{
      {"config.json", "{\"ok\":true}\n"},
      {"logs/sentinel.log", "line1\nline2\n"},
      {"models/bin.dat", binary},
      {"empty.txt", ""},
  };
  const std::string archive = build_zip(entries);
  ASSERT_GT(archive.size(), 22U);
  const auto parsed = read_zip(archive);
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  ASSERT_EQ(parsed.value().size(), entries.size());
  for (std::size_t i = 0; i < entries.size(); ++i) {
    EXPECT_EQ(parsed.value()[i].name, entries[i].name);
    EXPECT_EQ(parsed.value()[i].data, entries[i].data);
    EXPECT_EQ(parsed.value()[i].data.size(), entries[i].data.size());
  }
  const std::string empty_archive = build_zip({});
  const auto empty_parsed = read_zip(empty_archive);
  ASSERT_TRUE(empty_parsed.ok());
  EXPECT_TRUE(empty_parsed.value().empty());
}

TEST(ZipArchiveTest, RejectsMalformedArchives) {
  EXPECT_EQ(read_zip("").error().code, ErrorCode::parse_error);
  EXPECT_EQ(read_zip("not a zip archive at all").error().code, ErrorCode::parse_error);
  std::string archive = build_zip({{"a.txt", "hello"}});
  // Truncated central directory / end of central directory.
  EXPECT_EQ(read_zip(archive.substr(0, archive.size() - 5)).error().code,
            ErrorCode::parse_error);
  // Corrupt end-of-central-directory signature.
  const std::size_t eocd = archive.rfind("PK\x05\x06", std::string::npos, 4);
  ASSERT_NE(eocd, std::string::npos);
  archive[eocd + 3] = 'X';
  EXPECT_EQ(read_zip(archive).error().code, ErrorCode::parse_error);
}
