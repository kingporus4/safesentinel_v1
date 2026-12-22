#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

#include "api_test_support.hpp"
#include "app/runtime.hpp"

namespace {

using api_test::HttpSession;
using api_test::Reply;
using nlohmann::json;
using sentinel::app::Runtime;
using sentinel::app::RuntimeOptions;

class RuntimeSoakChaosTest : public ::testing::Test {
 protected:
  RuntimeSoakChaosTest() : dir_("runtime_soak") {}

  void SetUp() override {
    data_dir_ = dir_.path() / "data";
    config_path_ = dir_.path() / "site.json";
    webhook_ = std::make_unique<api_test::MockWebhook>();
    document_ = api_test::make_api_test_document(webhook_->url(), "Soak Site",
                                                 /*camera_enabled=*/true);
    api_test::write_file(config_path_, document_.dump(2));
    RuntimeOptions options;
    options.config_path = config_path_;
    options.data_dir = data_dir_;
    options.console_logging = false;
    options.media_child_executable = SENTINEL_MEDIA_CHILD_EXE;
    options.env_lookup = [](std::string_view name) -> std::string {
      if (name == "SAFE_SENTINEL_SETUP_TOKEN") {
        return "setup-token-soak";
      }
      return {};
    };
    options.http_enabled = true;
    options.bind_address = "127.0.0.1";
    options.http_port = 0;
    options.web_root = api_test::repo_web_root();
    runtime_ = std::make_unique<Runtime>(std::move(options));
    std::string error;
    int exit_code = -1;
    ASSERT_TRUE(runtime_->start(error, exit_code)) << error;
    port_ = runtime_->http_port();
    ASSERT_GT(port_, 0);
  }

  void TearDown() override {
    if (runtime_) {
      runtime_->stop();
    }
    runtime_.reset();
    webhook_.reset();
  }

  HttpSession create_admin() {
    HttpSession session("127.0.0.1", port_);
    const Reply setup = session.setup("setup-token-soak", "admin", "Admin-pass-123");
    EXPECT_EQ(setup.status, 201) << setup.body;
    const Reply login = session.login("admin", "Admin-pass-123");
    EXPECT_EQ(login.status, 200) << login.body;
    return session;
  }

  api_test::TempDir dir_;
  std::filesystem::path data_dir_;
  std::filesystem::path config_path_;
  json document_;
  std::unique_ptr<api_test::MockWebhook> webhook_;
  std::unique_ptr<Runtime> runtime_;
  int port_ = 0;
};

TEST_F(RuntimeSoakChaosTest, ShortSoakWithInvalidAndValidHotReloads) {
  HttpSession admin = create_admin();

  // Wait for the camera to come online (media child + tiny contract model).
  bool streaming = false;
  for (int attempt = 0; attempt < 200 && !streaming; ++attempt) {
    const Reply cameras = admin.get("/api/cameras");
    if (cameras.status == 200) {
      const json cameras_body = cameras.json_body();
      const json list = cameras_body.at("cameras");
      if (!list.empty() && list[0].contains("health") &&
          list[0].at("health").value("state", "") == "streaming") {
        streaming = true;
      }
    }
    if (!streaming) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }
  EXPECT_TRUE(streaming);

  const int initial_version = admin.get("/api/config").json_body().at("config_version").get<int>();
  for (int iteration = 0; iteration < 6; ++iteration) {
    const Reply health = admin.get("/api/system/health");
    ASSERT_EQ(health.status, 200) << health.body;
    const json body = health.json_body();
    EXPECT_EQ(body.at("status"), "ok");
    EXPECT_TRUE(body.at("components").at("database").at("ok").get<bool>());
    EXPECT_GE(body.at("components").at("system").at("rss_mb").get<double>(), 0.0);

    if (iteration % 2 == 0) {
      // Chaos: invalid config apply must be rejected without changing version.
      json invalid = document_;
      invalid["cameras"][0]["rules"][0]["notify"] = json::array({"missing_channel"});
      const Reply rejected = admin.post("/api/config/apply", invalid);
      EXPECT_EQ(rejected.status, 422) << rejected.body;
      EXPECT_EQ(admin.get("/api/config").json_body().at("config_version").get<int>(),
                initial_version + iteration / 2);
    } else {
      // Valid hot reload keeps the camera streaming and increments version.
      json renamed = document_;
      renamed["site"]["name"] = "Soak Site " + std::to_string(iteration);
      const Reply applied = admin.post("/api/config/apply", renamed);
      ASSERT_EQ(applied.status, 200) << applied.body;
      document_ = renamed;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
  }
  const Reply final_cameras = admin.get("/api/cameras");
  ASSERT_EQ(final_cameras.status, 200);
  const json final_cameras_body = final_cameras.json_body();
  const json camera_list = final_cameras_body.at("cameras");
  ASSERT_FALSE(camera_list.empty());
  EXPECT_EQ(camera_list[0].at("health").value("state", ""), "streaming");
  const Reply ready = admin.get("/api/health/ready");
  EXPECT_EQ(ready.status, 200);
}

}  // namespace
