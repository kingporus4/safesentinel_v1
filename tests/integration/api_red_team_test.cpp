#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "api/zip_archive.hpp"
#include "api_test_support.hpp"
#include "app/runtime.hpp"

namespace {

using api_test::HttpSession;
using api_test::Reply;
using nlohmann::json;
using sentinel::api::build_zip;
using sentinel::api::ZipEntry;
using sentinel::app::Runtime;
using sentinel::app::RuntimeOptions;

constexpr const char* kSetupToken = "setup-token-redteam";
constexpr const char* kAdminPassword = "Admin-pass-123";

class ApiRedTeamTest : public ::testing::Test {
 protected:
  ApiRedTeamTest() : dir_("api_redteam") {}

  void SetUp() override {
    data_dir_ = dir_.path() / "data";
    config_path_ = dir_.path() / "site.json";
    document_ = api_test::make_api_test_document("http://127.0.0.1:1/hook");
    api_test::write_file(config_path_, document_.dump(2));
    RuntimeOptions options;
    options.config_path = config_path_;
    options.data_dir = data_dir_;
    options.console_logging = false;
    options.media_child_executable = SENTINEL_MEDIA_CHILD_EXE;
    options.env_lookup = [](std::string_view name) -> std::string {
      if (name == "SAFE_SENTINEL_SETUP_TOKEN") {
        return kSetupToken;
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

  HttpSession create_admin() {
    HttpSession session("127.0.0.1", port_);
    const Reply setup = session.setup(kSetupToken, "admin", kAdminPassword);
    EXPECT_EQ(setup.status, 201) << setup.body;
    const Reply login = session.login("admin", kAdminPassword);
    EXPECT_EQ(login.status, 200) << login.body;
    return session;
  }

  api_test::TempDir dir_;
  std::filesystem::path data_dir_;
  std::filesystem::path config_path_;
  json document_;
  std::unique_ptr<Runtime> runtime_;
  int port_ = 0;
};

TEST_F(ApiRedTeamTest, SecurityHeadersAndSessionCookieHardening) {
  HttpSession anonymous("127.0.0.1", port_);
  const Reply health = anonymous.get("/api/health", /*use_auth=*/false);
  ASSERT_EQ(health.status, 200);
  EXPECT_EQ(health.header("X-Content-Type-Options"), "nosniff");
  EXPECT_EQ(health.header("X-Frame-Options"), "DENY");
  EXPECT_EQ(health.header("Referrer-Policy"), "no-referrer");
  EXPECT_NE(health.header("Content-Security-Policy").find("default-src 'self'"),
            std::string::npos);
  EXPECT_NE(health.header("Permissions-Policy").find("camera=()"), std::string::npos);
  EXPECT_EQ(health.header("X-Permitted-Cross-Domain-Policies"), "none");
  EXPECT_EQ(health.header("Cross-Origin-Opener-Policy"), "same-origin");
  EXPECT_EQ(health.header("Cross-Origin-Resource-Policy"), "same-origin");
  EXPECT_NE(health.header("Cache-Control").find("no-store"), std::string::npos);
  EXPECT_TRUE(health.header("Access-Control-Allow-Origin").empty());

  // Unauthenticated and forged sessions are rejected.
  EXPECT_EQ(anonymous.get("/api/events", /*use_auth=*/false).status, 401);
  anonymous.session_cookie = std::string(64, 'a');
  EXPECT_EQ(anonymous.get("/api/events").status, 401);

  HttpSession admin = create_admin();
  const std::string first_cookie = admin.session_cookie;
  const Reply login_again = admin.login("admin", kAdminPassword);
  ASSERT_EQ(login_again.status, 200);
  const std::string second_cookie = admin.session_cookie;
  ASSERT_FALSE(second_cookie.empty());
  ASSERT_FALSE(first_cookie.empty());
  for (const std::string& cookie : login_again.all_headers("Set-Cookie")) {
    if (cookie.rfind("safe_sentinel_session=", 0) == 0) {
      EXPECT_NE(cookie.find("HttpOnly"), std::string::npos);
      EXPECT_NE(cookie.find("SameSite=Strict"), std::string::npos);
    }
    if (cookie.rfind("safe_sentinel_csrf=", 0) == 0) {
      EXPECT_NE(cookie.find("HttpOnly"), std::string::npos);
      EXPECT_NE(cookie.find("SameSite=Strict"), std::string::npos);
    }
  }
  // Session tokens are freshly generated on every login (no fixation).
  EXPECT_NE(second_cookie, first_cookie);
  const Reply logout = admin.post("/api/auth/logout", json::object());
  ASSERT_EQ(logout.status, 200) << logout.body;
  EXPECT_TRUE(admin.session_cookie.empty());
  EXPECT_EQ(admin.get("/api/auth/me").status, 401);
}

TEST_F(ApiRedTeamTest, CsrfRequiresDoubleSubmitCookieAndJsonContentType) {
  HttpSession admin = create_admin();
  const json body{{"username", "bob"}, {"password", "Bobby-pass-123"}, {"role", "viewer"}};
  const Reply created = admin.post("/api/users", body);
  ASSERT_EQ(created.status, 201) << created.body;

  // Header present but CSRF cookie missing -> rejected (strict double submit).
  const std::string saved_cookie = admin.csrf_cookie;
  admin.csrf_cookie.clear();
  const Reply no_cookie = admin.post("/api/users", body);
  EXPECT_EQ(no_cookie.status, 403);
  EXPECT_EQ(no_cookie.json_body().at("error").at("code"), "csrf_failed");
  admin.csrf_cookie = "wrong-cookie-value";
  const Reply mismatch = admin.post("/api/users", body);
  EXPECT_EQ(mismatch.status, 403);
  admin.csrf_cookie = saved_cookie;

  // Non-JSON content types are refused for JSON endpoints.
  const Reply wrong_type = admin.request("POST", "/api/auth/login", "username=admin",
                                         "application/x-www-form-urlencoded", false, false);
  EXPECT_EQ(wrong_type.status, 415);

  // State-changing requests without a session never reach CSRF/handlers.
  HttpSession anonymous("127.0.0.1", port_);
  const Reply unauth = anonymous.post("/api/users", body, /*use_auth=*/false,
                                      /*use_csrf=*/false);
  EXPECT_EQ(unauth.status, 401);
}

TEST_F(ApiRedTeamTest, TraversalInjectionAndZipSlipAreRejected) {
  HttpSession admin = create_admin();

  // SQL injection payloads in filters return an empty result, not an error/all rows.
  const Reply injected =
      admin.get("/api/events?camera=cam_1%27%20OR%201%3D1%20--&status=all");
  ASSERT_EQ(injected.status, 200) << injected.body;
  EXPECT_EQ(injected.json_body().at("total"), 0);

  // Path traversal attempts never escape the evidence roots.
  EXPECT_EQ(admin.get("/api/events/..%2F..%2Fsecret/snapshot").status, 404);
  EXPECT_EQ(admin.get("/api/events/evt_missing/snapshot").status, 404);
  EXPECT_EQ(admin.get("/api/events/evt_missing/clip").status, 404);
  EXPECT_EQ(admin.get("/api/cameras/..%2F..%2Fetc/health").status, 404);

  // Zip-slip archive entries are rejected before restore even considers them.
  const std::string sqlite_header("SQLite format 3\0", 16);
  const std::string malicious_zip = build_zip({
      ZipEntry{"../evil.txt", "payload"},
      ZipEntry{"sentinel.db", sqlite_header},
      ZipEntry{"configs/sentinel.json", "{}"},
  });
  const Reply restore =
      admin.request("POST", "/api/system/restore?dry_run=1", malicious_zip, "application/zip",
                    true, true);
  EXPECT_EQ(restore.status, 422) << restore.body;

  const std::string absolute_zip = build_zip({
      ZipEntry{"/etc/evil.txt", "payload"},
      ZipEntry{"sentinel.db", sqlite_header},
      ZipEntry{"configs/sentinel.json", "{}"},
  });
  const Reply absolute = admin.request("POST", "/api/system/restore?dry_run=1", absolute_zip,
                                       "application/zip", true, true);
  EXPECT_EQ(absolute.status, 422) << absolute.body;
}

TEST_F(ApiRedTeamTest, SecretsStayOutOfConfigApiLogsAndDiagnostics) {
  // Restart this fixture's runtime with a config that embeds literal secrets
  // and credential-bearing camera/VLM environment references.
  if (runtime_) {
    runtime_->stop();
    runtime_.reset();
  }
  data_dir_ = dir_.path() / "secret_data";
  document_ = api_test::make_api_test_document("http://127.0.0.1:1/hook");
  document_["cameras"][0]["stream"]["url"] =
      "rtsp://camuser:cam-secret-pass@192.0.2.10:554/sub?token=cam-token-xyz";
  document_["verification"] = json{{"mode", "async"},
                                   {"endpoint_url_env", "SAFE_SENTINEL_VLM_URL"},
                                   {"api_key_env", "SAFE_SENTINEL_VLM_API_KEY"}};
  api_test::write_file(config_path_, document_.dump(2));

  RuntimeOptions options;
  options.config_path = config_path_;
  options.data_dir = data_dir_;
  options.console_logging = false;
  options.media_child_executable = SENTINEL_MEDIA_CHILD_EXE;
  options.env_lookup = [](std::string_view name) -> std::string {
    if (name == "SAFE_SENTINEL_SETUP_TOKEN") {
      return kSetupToken;
    }
    if (name == "SAFE_SENTINEL_VLM_API_KEY") {
      return "sk-vlm-secret-123";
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

  HttpSession admin = create_admin();
  const std::vector<std::string> secret_values = {"super-secret-value", "cam-secret-pass",
                                                  "cam-token-xyz", "sk-vlm-secret-123"};

  const Reply config = admin.get("/api/config");
  ASSERT_EQ(config.status, 200);
  const Reply exported = admin.get("/api/config/export");
  ASSERT_EQ(exported.status, 200);
  const Reply cameras = admin.get("/api/cameras");
  ASSERT_EQ(cameras.status, 200);
  EXPECT_EQ(cameras.body.find("rtsp://"), std::string::npos);
  const Reply health = admin.get("/api/system/health");
  ASSERT_EQ(health.status, 200);
  EXPECT_EQ(health.body.find("127.0.0.1:1/hook"), std::string::npos);
  const Reply logs = admin.get("/api/system/logs?limit=500");
  ASSERT_EQ(logs.status, 200);
  const Reply diagnostics = admin.get("/api/system/diagnostics");
  ASSERT_EQ(diagnostics.status, 200);
  const Reply events = admin.get("/api/events");
  ASSERT_EQ(events.status, 200);

  std::string log_file;
  {
    std::ifstream stream(data_dir_ / "logs" / "sentinel.log", std::ios::binary);
    log_file.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
  }
  ASSERT_FALSE(log_file.empty());

  const std::vector<std::pair<std::string, const std::string*>> haystacks = {
      {"config", &config.body},       {"export", &exported.body},
      {"cameras", &cameras.body},     {"health", &health.body},
      {"logs_api", &logs.body},       {"diagnostics", &diagnostics.body},
      {"events", &events.body},       {"log_file", &log_file},
  };
  for (const auto& [name, text] : haystacks) {
    for (const std::string& secret : secret_values) {
      EXPECT_EQ(text->find(secret), std::string::npos)
          << name << " leaked secret '" << secret << "'";
    }
  }
  EXPECT_NE(exported.body.find("***REDACTED***"), std::string::npos);
  EXPECT_NE(config.body.find("***REDACTED***"), std::string::npos);
}

}  // namespace
