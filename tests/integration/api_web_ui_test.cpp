#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <string>

#include "api_test_support.hpp"
#include "app/runtime.hpp"

namespace {

using api_test::HttpSession;
using api_test::Reply;
using nlohmann::json;
using sentinel::app::Runtime;
using sentinel::app::RuntimeOptions;

class ApiWebUiTest : public ::testing::Test {
 protected:
  ApiWebUiTest() : dir_("api_web_ui") {}

  void SetUp() override {
    data_dir_ = dir_.path() / "data";
    config_path_ = dir_.path() / "site.json";
    const json document = api_test::make_api_test_document("http://127.0.0.1:1/hook");
    api_test::write_file(config_path_, document.dump(2));
    RuntimeOptions options;
    options.config_path = config_path_;
    options.data_dir = data_dir_;
    options.console_logging = false;
    options.media_child_executable = SENTINEL_MEDIA_CHILD_EXE;
    options.env_lookup = [](std::string_view name) -> std::string {
      if (name == "SAFE_SENTINEL_SETUP_TOKEN") {
        return "setup-token-test";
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
  }

  api_test::TempDir dir_;
  std::filesystem::path data_dir_;
  std::filesystem::path config_path_;
  std::unique_ptr<Runtime> runtime_;
  int port_ = 0;
};

TEST_F(ApiWebUiTest, ServesStaticAdminAndGuardAssetsWithoutExternalDependencies) {
  HttpSession anonymous("127.0.0.1", port_);

  const Reply index = anonymous.get("/", /*use_auth=*/false);
  ASSERT_EQ(index.status, 200) << index.body;
  EXPECT_NE(index.header("Content-Type").find("text/html"), std::string::npos);
  EXPECT_NE(index.header("Content-Security-Policy").find("default-src 'self'"), std::string::npos);
  EXPECT_NE(index.body.find("Safe Sentinel"), std::string::npos);
  EXPECT_NE(index.body.find("src=\"/admin.js\""), std::string::npos);
  EXPECT_NE(index.body.find("src=\"/admin-config.js\""), std::string::npos);
  EXPECT_NE(index.body.find("href=\"/styles.css\""), std::string::npos);
  EXPECT_EQ(index.body.find("http://"), std::string::npos);
  EXPECT_EQ(index.body.find("https://"), std::string::npos);

  const Reply guard = anonymous.get("/guard", /*use_auth=*/false);
  ASSERT_EQ(guard.status, 200) << guard.body;
  EXPECT_NE(guard.header("Content-Type").find("text/html"), std::string::npos);
  EXPECT_NE(guard.body.find("All Clear"), std::string::npos);
  EXPECT_NE(guard.body.find("src=\"/desktop-bridge.js\""), std::string::npos);
  EXPECT_NE(guard.body.find("src=\"/guard.js\""), std::string::npos);
  EXPECT_NE(guard.body.find("href=\"/guard.css\""), std::string::npos);
  EXPECT_NE(guard.body.find("Checked / Handled"), std::string::npos);
  EXPECT_NE(guard.body.find("Authorized / Ignore"), std::string::npos);
  EXPECT_EQ(guard.body.find("http://"), std::string::npos);
  // The bridge must load before the guard controller uses it.
  const auto bridge_pos = guard.body.find("src=\"/desktop-bridge.js\"");
  const auto guard_js_pos = guard.body.find("src=\"/guard.js\"");
  EXPECT_LT(bridge_pos, guard_js_pos);

  // Client-friendly live overview + guided wizard assets are self-hosted.
  const Reply live = anonymous.get("/live", /*use_auth=*/false);
  ASSERT_EQ(live.status, 200) << live.body;
  EXPECT_NE(live.header("Content-Type").find("text/html"), std::string::npos);
  EXPECT_NE(live.body.find("src=\"/alert-center.js\""), std::string::npos);
  EXPECT_NE(live.body.find("src=\"/live.js\""), std::string::npos);
  EXPECT_NE(live.body.find("href=\"/live.css\""), std::string::npos);
  EXPECT_EQ(live.body.find("http://"), std::string::npos);
  EXPECT_NE(index.body.find("src=\"/wizard.js\""), std::string::npos);
  EXPECT_NE(index.body.find("src=\"/alert-center.js\""), std::string::npos);
  EXPECT_NE(index.body.find("href=\"/alert-center.css\""), std::string::npos);
  EXPECT_NE(index.body.find("href=\"/wizard.css\""), std::string::npos);
  EXPECT_NE(index.body.find("href=\"/desktop-chrome.css\""), std::string::npos);
  EXPECT_NE(index.body.find("href=\"/favicon.svg\""), std::string::npos);
  EXPECT_NE(live.body.find("href=\"/desktop-chrome.css\""), std::string::npos);
  EXPECT_NE(guard.body.find("href=\"/desktop-chrome.css\""), std::string::npos);

  const Reply bridge = anonymous.get("/desktop-bridge.js", /*use_auth=*/false);
  ASSERT_EQ(bridge.status, 200) << bridge.body;
  EXPECT_NE(bridge.header("Content-Type").find("javascript"), std::string::npos)
      << bridge.header("Content-Type");
  EXPECT_NE(bridge.body.find("window.chrome.webview"), std::string::npos);
  EXPECT_NE(bridge.body.find("notifyAlert"), std::string::npos);
  EXPECT_NE(bridge.body.find("'notify'"), std::string::npos);
  EXPECT_NE(bridge.body.find("event_id"), std::string::npos);
  EXPECT_NE(bridge.body.find("window-control"), std::string::npos);
  EXPECT_NE(bridge.body.find("ss-titlebar"), std::string::npos);

  const Reply guard_js = anonymous.get("/guard.js", /*use_auth=*/false);
  ASSERT_EQ(guard_js.status, 200) << guard_js.body;
  EXPECT_NE(guard_js.body.find("SafeSentinelDesktop"), std::string::npos);
  EXPECT_NE(guard_js.body.find("notifyDesktop"), std::string::npos);

  for (const char* path : {"/admin.js", "/admin-config.js", "/guard.js", "/desktop-bridge.js",
                           "/alert-center.js", "/wizard.js", "/live.js"}) {
    const Reply script = anonymous.get(path, /*use_auth=*/false);
    ASSERT_EQ(script.status, 200) << path;
    EXPECT_NE(script.header("Content-Type").find("javascript"), std::string::npos)
        << script.header("Content-Type");
    EXPECT_GT(script.body.size(), 500U) << path;
    // No external scripts, stylesheets or API calls (everything is same-origin).
    EXPECT_EQ(script.body.find("src=\"http"), std::string::npos) << path;
    EXPECT_EQ(script.body.find("href=\"http"), std::string::npos) << path;
    EXPECT_EQ(script.body.find("fetch(\"http"), std::string::npos) << path;
  }
  for (const char* path : {"/styles.css", "/guard.css", "/desktop-chrome.css"}) {
    const Reply style = anonymous.get(path, /*use_auth=*/false);
    ASSERT_EQ(style.status, 200) << path;
    EXPECT_NE(style.header("Content-Type").find("text/css"), std::string::npos);
    EXPECT_EQ(style.body.find("url(http"), std::string::npos) << path;
    EXPECT_EQ(style.body.find("@import"), std::string::npos) << path;
  }
  const Reply favicon = anonymous.get("/favicon.svg", /*use_auth=*/false);
  ASSERT_EQ(favicon.status, 200) << favicon.body;
  EXPECT_NE(favicon.header("Content-Type").find("svg"), std::string::npos);
}

TEST_F(ApiWebUiTest, ScriptsAvoidInlineHandlersAndDangerousPatterns) {
  HttpSession anonymous("127.0.0.1", port_);
  for (const char* path : {"/admin.js", "/admin-config.js", "/guard.js", "/desktop-bridge.js",
                           "/alert-center.js", "/wizard.js", "/live.js"}) {
    const Reply script = anonymous.get(path, /*use_auth=*/false);
    ASSERT_EQ(script.status, 200) << path;
    // CSP script-src 'self' forbids inline handlers; keep scripts clean.
    EXPECT_EQ(script.body.find("onclick="), std::string::npos) << path;
    EXPECT_EQ(script.body.find("eval("), std::string::npos) << path;
    // Guard view must not show technical jargon in its own UI labels.
    if (std::string(path) == "/guard.js") {
      EXPECT_EQ(script.body.find("track_id"), std::string::npos);
      EXPECT_EQ(script.body.find("z_score"), std::string::npos);
    }
  }
  // The guard page never links to admin/configuration/settings panels.
  const Reply guard = anonymous.get("/guard", /*use_auth=*/false);
  ASSERT_EQ(guard.status, 200);
  EXPECT_EQ(guard.body.find("/admin.js"), std::string::npos);
  EXPECT_EQ(guard.body.find("settings"), std::string::npos);
}

}  // namespace
