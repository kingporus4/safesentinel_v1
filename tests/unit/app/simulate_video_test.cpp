#include "app/cli.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <nlohmann/json.hpp>

namespace {

using nlohmann::json;

std::string fixture_video() {
  return (std::filesystem::path(SENTINEL_SOURCE_DIR) / "tests" / "fixtures" / "video" /
          "sample_160x90_10fps.mp4")
      .string();
}

class TempFile {
 public:
  explicit TempFile(const std::string& name, const std::string& content) {
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() /
            ("sentinel_sim_test_" + std::to_string(stamp) + "_" + name);
    std::ofstream stream(path_, std::ios::binary | std::ios::trunc);
    stream.write(content.data(), static_cast<std::streamsize>(content.size()));
    stream.close();
  }
  ~TempFile() {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;

  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

json run_and_parse(const std::filesystem::path& video, int& exit_code, double analysis_fps = 3.0,
                   double evidence_fps = 5.0) {
  std::ostringstream out;
  exit_code = sentinel::app::run_simulate_video(video, out, analysis_fps, evidence_fps);
  try {
    return json::parse(out.str());
  } catch (const std::exception& error) {
    ADD_FAILURE() << "summary is not valid JSON: " << error.what() << "\n" << out.str();
    return json::object();
  }
}

}  // namespace

TEST(SimulateVideoTest, DecodesFixtureAndSamplesAtDefaultRates) {
  int exit_code = -1;
  const json summary = run_and_parse(fixture_video(), exit_code);
  EXPECT_EQ(exit_code, sentinel::app::kExitOk) << summary.dump();
  EXPECT_EQ(summary.at("ok"), true);
  EXPECT_EQ(summary.at("video"), fixture_video());
  EXPECT_DOUBLE_EQ(summary.at("analysis_fps").get<double>(), 3.0);
  EXPECT_DOUBLE_EQ(summary.at("evidence_fps").get<double>(), 5.0);
  EXPECT_EQ(summary.at("frames_decoded"), 12);
  EXPECT_EQ(summary.at("frames_analyzed"), 4);
  EXPECT_EQ(summary.at("frames_evidence"), 6);
  EXPECT_EQ(summary.at("decode_errors"), 0);
  EXPECT_EQ(summary.at("reconnects"), 0);
  EXPECT_EQ(summary.at("first_pts_ms"), 0);
  EXPECT_EQ(summary.at("last_pts_ms"), 1100);
  EXPECT_FALSE(summary.contains("error"));
}

TEST(SimulateVideoTest, HonorsCustomSamplingRates) {
  int exit_code = -1;
  const json summary = run_and_parse(fixture_video(), exit_code, 2.0, 10.0);
  EXPECT_EQ(exit_code, sentinel::app::kExitOk) << summary.dump();
  EXPECT_EQ(summary.at("ok"), true);
  EXPECT_EQ(summary.at("frames_decoded"), 12);
  EXPECT_EQ(summary.at("frames_analyzed"), 3);
  EXPECT_EQ(summary.at("frames_evidence"), 12);
}

TEST(SimulateVideoTest, ReportsMissingFile) {
  const auto missing = std::filesystem::temp_directory_path() /
                       "sentinel_sim_test_missing_video_xyz.mp4";
  std::error_code ignored;
  std::filesystem::remove(missing, ignored);

  int exit_code = -1;
  const json summary = run_and_parse(missing, exit_code);
  EXPECT_EQ(exit_code, sentinel::app::kExitStartupFailed);
  EXPECT_EQ(summary.at("ok"), false);
  EXPECT_EQ(summary.at("frames_decoded"), 0);
  ASSERT_TRUE(summary.contains("error"));
  EXPECT_FALSE(summary.at("error").get<std::string>().empty());
}

TEST(SimulateVideoTest, ReportsCorruptInput) {
  const TempFile corrupt("corrupt.mp4", std::string(4096, '\x5a'));
  int exit_code = -1;
  const json summary = run_and_parse(corrupt.path(), exit_code);
  EXPECT_EQ(exit_code, sentinel::app::kExitStartupFailed);
  EXPECT_EQ(summary.at("ok"), false);
  EXPECT_EQ(summary.at("frames_decoded"), 0);
  ASSERT_TRUE(summary.contains("error"));
  EXPECT_FALSE(summary.at("error").get<std::string>().empty());
}
