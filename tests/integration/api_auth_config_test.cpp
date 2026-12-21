#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "api_test_support.hpp"
#include "app/runtime.hpp"
#include "store/auth_repo.hpp"
#include "store/sqlite.hpp"

namespace {

using api_test::HttpSession;
using api_test::Reply;
using nlohmann::json;
using sentinel::app::Runtime;
using sentinel::app::RuntimeOptions;

constexpr const char* kSetupToken = "setup-token-test";
constexpr const char* kAdminPassword = "Admin-pass-123";

class ApiServerTest : public ::testing::Test {
 protected:
  ApiServerTest() : dir_("api_server") {}

  void SetUp() override {
    data_dir_ = dir_.path() / "data";
    config_path_ = dir_.path() / "site.json";
    webhook_ = std::make_unique<api_test::MockWebhook>();
    document_ = api_test::make_api_test_document(webhook_->url());
    api_test::write_file(config_path_, document_.dump(2));
    api_test::seed_database(data_dir_);
    start_runtime();
  }

  void TearDown() override {
    if (runtime_) {
      runtime_->stop();
    }
    runtime_.reset();
    webhook_.reset();
  }

  void start_runtime() {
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

  HttpSession make_session() { return HttpSession("127.0.0.1", port_); }

  void create_admin_and_login(HttpSession& session, const std::string& username = "admin",
                              const std::string& password = kAdminPassword) {
    const Reply setup = session.setup(kSetupToken, username, password);
    ASSERT_EQ(setup.status, 201) << setup.body;
    const Reply login = session.login(username, password);
    ASSERT_EQ(login.status, 200) << login.body;
    ASSERT_FALSE(session.csrf_header.empty());
  }

  api_test::TempDir dir_;
  std::filesystem::path data_dir_;
  std::filesystem::path config_path_;
  json document_;
  std::unique_ptr<api_test::MockWebhook> webhook_;
  std::unique_ptr<Runtime> runtime_;
  int port_ = 0;
};

TEST_F(ApiServerTest, HealthSecurityHeadersSetupAndLoginFlow) {
  HttpSession anonymous("127.0.0.1", port_);

  const Reply health = anonymous.get("/api/health", /*use_auth=*/false);
  ASSERT_EQ(health.status, 200) << health.body;
  const json health_body = health.json_body();
  EXPECT_EQ(health_body.at("status"), "ok");
  EXPECT_NE(health_body.at("version").get<std::string>().find("0.1.0"), std::string::npos);
  EXPECT_EQ(health.header("X-Content-Type-Options"), "nosniff");
  EXPECT_EQ(health.header("X-Frame-Options"), "DENY");
  EXPECT_NE(health.header("Content-Security-Policy").find("default-src 'self'"),
            std::string::npos);
  EXPECT_EQ(health.header("Referrer-Policy"), "no-referrer");
  EXPECT_EQ(health.header("Cache-Control"), "no-store");

  const Reply ready = anonymous.get("/api/health/ready", /*use_auth=*/false);
  ASSERT_EQ(ready.status, 200) << ready.body;
  EXPECT_TRUE(ready.json_body().at("ready").get<bool>());
  EXPECT_TRUE(ready.json_body().at("checks").at("database").get<bool>());
  EXPECT_TRUE(ready.json_body().at("checks").at("config").get<bool>());
  EXPECT_TRUE(ready.json_body().at("checks").at("http").get<bool>());

  const Reply status = anonymous.get("/api/setup/status", /*use_auth=*/false);
  ASSERT_EQ(status.status, 200);
  EXPECT_TRUE(status.json_body().at("setup_required").get<bool>());
  EXPECT_EQ(runtime_->setup_token(), kSetupToken);

  // Wrong bootstrap token, weak password and invalid username are rejected.
  EXPECT_EQ(anonymous.post("/api/setup",
                           json{{"token", "wrong-token"},
                                {"username", "admin"},
                                {"password", kAdminPassword}},
                           /*use_auth=*/false, /*use_csrf=*/false)
                .status,
            401);
  EXPECT_EQ(anonymous.setup(kSetupToken, "admin", "short").status, 422);
  EXPECT_EQ(anonymous.setup(kSetupToken, "ab", kAdminPassword).status, 422);

  // Successful setup applies optional initial site fields (bumps config version).
  const Reply created = anonymous.setup(kSetupToken, "admin", kAdminPassword,
                                        json{{"site_name", "Renamed Yard"}});
  ASSERT_EQ(created.status, 201) << created.body;
  EXPECT_TRUE(created.json_body().at("ok").get<bool>());
  EXPECT_EQ(created.json_body().at("user").at("role"), "admin");
  EXPECT_EQ(created.json_body().at("config_version"), 2);
  EXPECT_FALSE(created.json_body().at("setup_required").get<bool>());
  EXPECT_FALSE(anonymous.get("/api/setup/status", false).json_body().at("setup_required").get<bool>());
  EXPECT_TRUE(runtime_->setup_token().empty());
  EXPECT_EQ(anonymous.setup(kSetupToken, "other", "Other-pass-123").status, 409);

  // Login failures and success.
  const Reply wrong = anonymous.post("/api/auth/login",
                                     json{{"username", "admin"}, {"password", "wrong-password-1"}},
                                     /*use_auth=*/false, /*use_csrf=*/false);
  ASSERT_EQ(wrong.status, 401);
  EXPECT_EQ(wrong.json_body().at("error").at("code"), "unauthorized");

  HttpSession admin("127.0.0.1", port_);
  const Reply login = admin.login("admin", kAdminPassword);
  ASSERT_EQ(login.status, 200) << login.body;
  const json login_body = login.json_body();
  EXPECT_EQ(login_body.at("user").at("username"), "admin");
  EXPECT_EQ(login_body.at("user").at("role"), "admin");
  EXPECT_EQ(login_body.at("csrf_token").get<std::string>(), admin.csrf_header);
  ASSERT_FALSE(admin.session_cookie.empty());
  const std::vector<std::string> cookies = login.all_headers("Set-Cookie");
  bool saw_session_cookie = false;
  bool saw_csrf_cookie = false;
  for (const std::string& cookie : cookies) {
    if (cookie.rfind("safe_sentinel_session=", 0) == 0) {
      saw_session_cookie = true;
      EXPECT_NE(cookie.find("HttpOnly"), std::string::npos) << cookie;
      EXPECT_NE(cookie.find("SameSite=Strict"), std::string::npos) << cookie;
      EXPECT_NE(cookie.find("Path=/"), std::string::npos) << cookie;
    }
    if (cookie.rfind("safe_sentinel_csrf=", 0) == 0) {
      saw_csrf_cookie = true;
    }
  }
  EXPECT_TRUE(saw_session_cookie);
  EXPECT_TRUE(saw_csrf_cookie);

  const Reply me = admin.get("/api/auth/me");
  ASSERT_EQ(me.status, 200) << me.body;
  EXPECT_EQ(me.json_body().at("user").at("username"), "admin");
  EXPECT_EQ(me.json_body().at("site_name"), "Renamed Yard");
  EXPECT_EQ(me.json_body().at("csrf_token"), admin.csrf_header);

  // Unauthenticated requests are rejected; logout invalidates the session.
  EXPECT_EQ(anonymous.get("/api/events", /*use_auth=*/false).status, 401);
  EXPECT_EQ(anonymous.get("/api/events").status, 401);
  const Reply logout = admin.post("/api/auth/logout", json::object());
  ASSERT_EQ(logout.status, 200) << logout.body;
  EXPECT_TRUE(admin.session_cookie.empty());
  EXPECT_EQ(admin.get("/api/auth/me").status, 401);
}

TEST_F(ApiServerTest, EnforcesCsrfJsonContentTypeAndPayloadLimits) {
  HttpSession admin = make_session();
  create_admin_and_login(admin);

  // Non-JSON content types are rejected (JSON-only APIs).
  const Reply text_plain = admin.request(
      "POST", "/api/users",
      json{{"username", "bob"}, {"password", "Bobby-pass-123"}, {"role", "viewer"}}.dump(),
      "text/plain");
  ASSERT_EQ(text_plain.status, 415);
  EXPECT_EQ(text_plain.json_body().at("error").at("code"), "unsupported_media_type");

  // Malformed JSON.
  const Reply malformed = admin.request("POST", "/api/users", "{not-json", "application/json");
  ASSERT_EQ(malformed.status, 400);
  EXPECT_EQ(malformed.json_body().at("error").at("code"), "invalid_argument");

  // Missing and wrong CSRF tokens.
  const std::string valid_body =
      json{{"username", "bob"}, {"password", "Bobby-pass-123"}, {"role", "viewer"}}.dump();
  const Reply no_csrf =
      admin.request("POST", "/api/users", valid_body, "application/json", true, false);
  ASSERT_EQ(no_csrf.status, 403);
  EXPECT_EQ(no_csrf.json_body().at("error").at("code"), "csrf_failed");
  const std::string saved_csrf = admin.csrf_header;
  admin.csrf_header = "wrong-csrf-token";
  const Reply wrong_csrf = admin.post("/api/users", json{{"username", "bob"},
                                                         {"password", "Bobby-pass-123"},
                                                         {"role", "viewer"}});
  admin.csrf_header = saved_csrf;
  ASSERT_EQ(wrong_csrf.status, 403);
  EXPECT_EQ(wrong_csrf.json_body().at("error").at("code"), "csrf_failed");
  const Reply created = admin.post("/api/users", json{{"username", "bob"},
                                                      {"password", "Bobby-pass-123"},
                                                      {"role", "viewer"}});
  ASSERT_EQ(created.status, 201) << created.body;

  // Unknown API route returns the JSON error model.
  const Reply missing = admin.get("/api/does-not-exist");
  ASSERT_EQ(missing.status, 404);
  EXPECT_EQ(missing.json_body().at("error").at("code"), "not_found");

  // Oversized payloads are rejected before touching handlers.
  const std::string huge = std::string(2U * 1024U * 1024U + 100U, 'a');
  const Reply too_large = admin.request("POST", "/api/auth/login", huge, "application/json", false,
                                        false);
  ASSERT_EQ(too_large.status, 413);
  EXPECT_EQ(too_large.json_body().at("error").at("code"), "payload_too_large");
}

TEST_F(ApiServerTest, UserManagementRbacLockoutAndPasswords) {
  HttpSession admin = make_session();
  create_admin_and_login(admin);

  const Reply viewer = admin.post("/api/users", json{{"username", "viewer1"},
                                                     {"password", "Viewer-pass-123"},
                                                     {"role", "viewer"}});
  ASSERT_EQ(viewer.status, 201) << viewer.body;
  const std::int64_t viewer_id = viewer.json_body().at("user").at("id").get<std::int64_t>();
  const Reply guard = admin.post("/api/users", json{{"username", "guard1"},
                                                    {"password", "Guard-pass-123"},
                                                    {"role", "operator"}});
  ASSERT_EQ(guard.status, 201) << guard.body;
  const std::int64_t guard_id = guard.json_body().at("user").at("id").get<std::int64_t>();
  EXPECT_EQ(admin.post("/api/users", json{{"username", "viewer1"},
                                          {"password", "Viewer-pass-123"},
                                          {"role", "viewer"}})
                .status,
            409);
  EXPECT_EQ(admin.post("/api/users", json{{"username", "root1"},
                                          {"password", "Rooty-pass-123"},
                                          {"role", "superuser"}})
                .status,
            422);
  EXPECT_EQ(admin.post("/api/users", json{{"username", "weak1"},
                                          {"password", "password123"},
                                          {"role", "viewer"}})
                .status,
            422);
  const Reply users = admin.get("/api/users");
  ASSERT_EQ(users.status, 200);
  EXPECT_EQ(users.json_body().at("users").size(), 3U);

  // The last admin cannot demote or delete themselves.
  EXPECT_EQ(admin.patch("/api/users/1", json{{"role", "viewer"}}).status, 409);
  EXPECT_EQ(admin.del("/api/users/1").status, 409);

  // Viewer: read-only access.
  HttpSession viewer_session = make_session();
  ASSERT_EQ(viewer_session.login("viewer1", "Viewer-pass-123").status, 200);
  EXPECT_EQ(viewer_session.get("/api/events").status, 200);
  EXPECT_EQ(viewer_session.get("/api/cameras").status, 200);
  EXPECT_EQ(viewer_session.post("/api/events/evt_alpha/feedback", json{{"verdict", "confirmed"}})
                .status,
            403);
  EXPECT_EQ(viewer_session.get("/api/config").status, 403);
  EXPECT_EQ(viewer_session.get("/api/users").status, 403);
  EXPECT_EQ(viewer_session.get("/api/alerts/outbox").status, 403);
  EXPECT_EQ(viewer_session.get("/api/system/logs").status, 403);
  EXPECT_EQ(viewer_session.get("/api/guard/overview").status, 403);

  // Operator: Guard Co-Pilot + verdicts, no admin surfaces.
  HttpSession guard_session = make_session();
  ASSERT_EQ(guard_session.login("guard1", "Guard-pass-123").status, 200);
  EXPECT_EQ(guard_session.get("/api/guard/overview").status, 200);
  EXPECT_EQ(guard_session.get("/api/events").status, 200);
  EXPECT_EQ(guard_session.post("/api/events/evt_alpha/feedback", json{{"verdict", "confirmed"}})
                .status,
            200);
  EXPECT_EQ(guard_session.get("/api/config").status, 403);
  EXPECT_EQ(guard_session.post("/api/config/apply", json::object()).status, 403);
  EXPECT_EQ(guard_session.get("/api/system/logs").status, 403);
  EXPECT_EQ(guard_session.get("/api/alerts/outbox").status, 403);
  EXPECT_EQ(guard_session.get("/api/auth/me").json_body().at("user").at("role"), "operator");

  // Login lockout after 5 failed attempts for username+IP.
  HttpSession attacker = make_session();
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(attacker.login("viewer1", "wrong-password-1").status, 401) << i;
  }
  EXPECT_EQ(attacker.login("viewer1", "wrong-password-1").status, 429);
  const Reply locked_reply = attacker.login("viewer1", "Viewer-pass-123");
  EXPECT_EQ(locked_reply.status, 429);
  EXPECT_EQ(locked_reply.json_body().at("error").at("code"), "rate_limited");
  // Other accounts are unaffected.
  EXPECT_EQ(make_session().login("guard1", "Guard-pass-123").status, 200);

  // Admin role change + password reset revokes the target's sessions.
  const Reply updated = admin.patch("/api/users/" + std::to_string(guard_id),
                                    json{{"role", "viewer"}, {"password", "Guard-pass-456"}});
  ASSERT_EQ(updated.status, 200) << updated.body;
  // Password reset revokes the target's existing sessions.
  EXPECT_EQ(guard_session.get("/api/guard/overview").status, 401);
  EXPECT_EQ(make_session().login("guard1", "Guard-pass-123").status, 401);
  HttpSession demoted = make_session();
  const Reply demoted_login = demoted.login("guard1", "Guard-pass-456");
  ASSERT_EQ(demoted_login.status, 200);
  EXPECT_EQ(demoted_login.json_body().at("user").at("role"), "viewer");

  // Self-service password change.
  EXPECT_EQ(admin.post("/api/auth/password", json{{"current_password", "wrong-current-1"},
                                                  {"new_password", "Admin-pass-456"}})
                .status,
            401);
  const Reply changed = admin.post("/api/auth/password",
                                   json{{"current_password", kAdminPassword},
                                        {"new_password", "Admin-pass-456"}});
  ASSERT_EQ(changed.status, 200) << changed.body;
  EXPECT_EQ(make_session().login("admin", kAdminPassword).status, 401);
  EXPECT_EQ(make_session().login("admin", "Admin-pass-456").status, 200);

  // Delete a user; audit records exist in the database.
  EXPECT_EQ(admin.del("/api/users/" + std::to_string(viewer_id)).status, 200);
  EXPECT_EQ(admin.get("/api/users").json_body().at("users").size(), 2U);

  auto opened = sentinel::store::Database::open(data_dir_ / "sentinel.db");
  ASSERT_TRUE(opened.ok());
  sentinel::store::AuthRepo auth_repo(opened.value());
  const auto audit = auth_repo.list_audit(200);
  ASSERT_TRUE(audit.ok());
  bool saw_user_create = false;
  bool saw_user_delete = false;
  bool saw_password_change = false;
  bool saw_login_failed = false;
  for (const auto& record : audit.value()) {
    saw_user_create = saw_user_create || record.action == "user.create";
    saw_user_delete = saw_user_delete || record.action == "user.delete";
    saw_password_change = saw_password_change || record.action == "auth.password_change";
    saw_login_failed = saw_login_failed || record.action == "auth.login_failed";
  }
  EXPECT_TRUE(saw_user_create);
  EXPECT_TRUE(saw_user_delete);
  EXPECT_TRUE(saw_password_change);
  EXPECT_TRUE(saw_login_failed);
  (void)opened.value().close();
}

TEST_F(ApiServerTest, ConfigDraftValidateApplyRollbackExportImport) {
  HttpSession admin = make_session();
  create_admin_and_login(admin);

  const Reply current = admin.get("/api/config");
  ASSERT_EQ(current.status, 200) << current.body;
  EXPECT_EQ(current.json_body().at("config_version"), 1);
  EXPECT_EQ(current.json_body().at("config").at("site").at("name"), "API Test Site");
  EXPECT_EQ(current.json_body().at("config").at("alert_channels").at("webhook_erp").at("secret"),
            "***REDACTED***");
  EXPECT_EQ(current.body.find("super-secret-value"), std::string::npos);
  EXPECT_TRUE(admin.get("/api/config/draft").json_body().at("draft").is_null());

  // Validation error report with field paths.
  json invalid = document_;
  invalid["runtime"]["evidence"]["disk_warn_ratio"] = 0.95;
  invalid["runtime"]["evidence"]["disk_critical_ratio"] = 0.90;
  const Reply validation = admin.post("/api/config/validate", invalid);
  ASSERT_EQ(validation.status, 200) << validation.body;
  const json report = validation.json_body();
  EXPECT_FALSE(report.at("ok").get<bool>());
  bool saw_path = false;
  for (const auto& error : report.at("errors")) {
    if (error.value("path", "") == "/runtime/evidence/disk_warn_ratio") {
      saw_path = true;
      EXPECT_EQ(error.value("code", ""), "invalid_value");
    }
  }
  EXPECT_TRUE(saw_path) << report.dump();

  // Save a draft derived from the redacted config (secret marker restored on disk).
  json draft_doc = current.json_body().at("config");
  draft_doc["site"]["name"] = "Draft Yard";
  draft_doc["runtime"]["evidence"]["overlay"] = false;
  ASSERT_EQ(admin.put("/api/config/draft", draft_doc).status, 200);
  const Reply draft = admin.get("/api/config/draft");
  ASSERT_EQ(draft.status, 200);
  EXPECT_EQ(draft.json_body().at("draft").at("site").at("name"), "Draft Yard");
  EXPECT_EQ(draft.json_body().at("draft").at("alert_channels").at("webhook_erp").at("secret"),
            "***REDACTED***");

  // Apply the saved draft (empty body).
  const Reply applied =
      admin.request("POST", "/api/config/apply", {}, "application/json", true, true);
  ASSERT_EQ(applied.status, 200) << applied.body;
  EXPECT_EQ(applied.json_body().at("config_version"), 2);
  const json after_apply = admin.get("/api/config").json_body();
  EXPECT_EQ(after_apply.at("config_version"), 2);
  EXPECT_EQ(after_apply.at("config").at("site").at("name"), "Draft Yard");
  EXPECT_FALSE(after_apply.at("config").at("runtime").at("evidence").at("overlay").get<bool>());
  EXPECT_TRUE(admin.get("/api/config/draft").json_body().at("draft").is_null());
  const std::string config_file = api_test::read_file(config_path_);
  EXPECT_NE(config_file.find("Draft Yard"), std::string::npos);
  EXPECT_NE(config_file.find("super-secret-value"), std::string::npos);

  // Applying an invalid document fails with 422 and leaves state untouched.
  json invalid_apply = after_apply.at("config");
  invalid_apply["runtime"]["evidence"]["disk_warn_ratio"] = 0.99;
  invalid_apply["runtime"]["evidence"]["disk_critical_ratio"] = 0.90;
  const Reply rejected = admin.post("/api/config/apply", invalid_apply);
  ASSERT_EQ(rejected.status, 422) << rejected.body;
  EXPECT_FALSE(rejected.json_body().at("ok").get<bool>());
  EXPECT_FALSE(rejected.json_body().at("errors").empty());
  EXPECT_EQ(rejected.json_body().at("config_version"), 2);
  EXPECT_EQ(admin.get("/api/config").json_body().at("config").at("site").at("name"),
            "Draft Yard");

  // History and rollback.
  const Reply history = admin.get("/api/config/history");
  ASSERT_EQ(history.status, 200);
  ASSERT_EQ(history.json_body().at("versions").size(), 2U);
  EXPECT_EQ(history.json_body().at("versions")[0].at("version"), 2);
  EXPECT_EQ(history.json_body().at("versions")[0].at("source"), "ui");
  EXPECT_EQ(history.json_body().at("versions")[0].at("actor"), "admin");
  EXPECT_EQ(history.json_body().at("versions")[1].at("version"), 1);
  EXPECT_EQ(history.json_body().at("versions")[1].at("source"), "file");

  const Reply rolled =
      admin.request("POST", "/api/config/rollback/1", {}, "application/json", true, true);
  ASSERT_EQ(rolled.status, 200) << rolled.body;
  EXPECT_EQ(rolled.json_body().at("config_version"), 3);
  EXPECT_EQ(admin.get("/api/config").json_body().at("config").at("site").at("name"),
            "API Test Site");
  EXPECT_EQ(admin.get("/api/config/history").json_body().at("versions")[0].at("source"),
            "rollback");
  EXPECT_EQ(admin.request("POST", "/api/config/rollback/99", {}, "application/json", true, true)
                .status,
            404);

  // Import.
  json import_doc = admin.get("/api/config").json_body().at("config");
  import_doc["site"]["name"] = "Imported Yard";
  const Reply imported = admin.post("/api/config/import", import_doc);
  ASSERT_EQ(imported.status, 200) << imported.body;
  EXPECT_EQ(imported.json_body().at("config_version"), 4);
  EXPECT_EQ(admin.get("/api/config").json_body().at("config").at("site").at("name"),
            "Imported Yard");
  EXPECT_EQ(admin.get("/api/config/history").json_body().at("versions")[0].at("source"),
            "import");

  // Export is redacted and downloadable.
  const Reply exported = admin.get("/api/config/export");
  ASSERT_EQ(exported.status, 200) << exported.body;
  EXPECT_NE(exported.header("Content-Disposition").find("attachment"), std::string::npos);
  EXPECT_EQ(exported.body.find("super-secret-value"), std::string::npos);
  EXPECT_NE(exported.body.find("***REDACTED***"), std::string::npos);
  const json exported_json = json::parse(exported.body);
  EXPECT_EQ(exported_json.at("site").at("name"), "Imported Yard");

  // JSON Schema endpoint.
  const Reply schema = admin.get("/api/schemas/site-config");
  ASSERT_EQ(schema.status, 200);
  const json schema_json = json::parse(schema.body);
  EXPECT_TRUE(schema_json.contains("properties"));
  EXPECT_TRUE(schema_json.contains("definitions"));

  // Audit records config lifecycle actions.
  auto opened = sentinel::store::Database::open(data_dir_ / "sentinel.db");
  ASSERT_TRUE(opened.ok());
  sentinel::store::AuthRepo auth_repo(opened.value());
  const auto audit = auth_repo.list_audit(200);
  ASSERT_TRUE(audit.ok());
  bool saw_apply = false;
  bool saw_rollback = false;
  bool saw_import = false;
  for (const auto& record : audit.value()) {
    saw_apply = saw_apply || record.action == "config.apply";
    saw_rollback = saw_rollback || record.action == "config.rollback";
    saw_import = saw_import || record.action == "config.import";
  }
  EXPECT_TRUE(saw_apply);
  EXPECT_TRUE(saw_rollback);
  EXPECT_TRUE(saw_import);
  (void)opened.value().close();
}

TEST_F(ApiServerTest, HotReloadEnablesCameraAndServesPreview) {
  HttpSession admin = make_session();
  create_admin_and_login(admin);

  const Reply cameras_before = admin.get("/api/cameras");
  ASSERT_EQ(cameras_before.status, 200);
  ASSERT_EQ(cameras_before.json_body().at("cameras").size(), 1U);
  EXPECT_FALSE(cameras_before.json_body().at("cameras")[0].at("enabled").get<bool>());
  EXPECT_EQ(cameras_before.json_body().at("cameras")[0].at("health").at("state"), "unknown");

  // Enable the camera through the configuration API (hot reload starts a runner).
  json enabled = admin.get("/api/config").json_body().at("config");
  enabled["cameras"][0]["enabled"] = true;
  const Reply applied = admin.post("/api/config/apply", enabled);
  ASSERT_EQ(applied.status, 200) << applied.body;
  EXPECT_EQ(applied.json_body().at("config_version"), 2);

  bool streaming = false;
  for (int attempt = 0; attempt < 60 && !streaming; ++attempt) {
    const Reply health = admin.get("/api/cameras/cam_1/health");
    if (health.status == 200 && health.json_body().value("state", "") == "streaming") {
      streaming = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  ASSERT_TRUE(streaming) << "camera did not reach streaming after hot reload";

  // Preview: first request registers viewer interest, the runner then
  // publishes annotated JPEGs (<= 3 fps) and a later request returns one.
  bool preview_ok = false;
  std::string preview_body;
  for (int attempt = 0; attempt < 50 && !preview_ok; ++attempt) {
    const Reply preview = admin.get("/api/cameras/cam_1/preview.jpg");
    if (preview.status == 200) {
      preview_ok = true;
      preview_body = preview.body;
      EXPECT_EQ(preview.header("Content-Type"), "image/jpeg");
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  ASSERT_TRUE(preview_ok) << "no preview was published";
  ASSERT_GE(preview_body.size(), 2U);
  EXPECT_EQ(static_cast<unsigned char>(preview_body[0]), 0xFFU);
  EXPECT_EQ(static_cast<unsigned char>(preview_body[1]), 0xD8U);

  // Pipeline-only change (zone/rule rename) keeps the runner streaming.
  json renamed = admin.get("/api/config").json_body().at("config");
  renamed["cameras"][0]["zones"][0]["name"] = "Changed Bay";
  renamed["cameras"][0]["rules"][0]["name"] = "Renamed rule";
  const Reply reconfigured = admin.post("/api/config/apply", renamed);
  ASSERT_EQ(reconfigured.status, 200) << reconfigured.body;
  EXPECT_EQ(reconfigured.json_body().at("config_version"), 3);
  bool still_streaming = false;
  for (int attempt = 0; attempt < 30 && !still_streaming; ++attempt) {
    const Reply health = admin.get("/api/cameras/cam_1/health");
    if (health.status == 200 && health.json_body().value("state", "") == "streaming") {
      still_streaming = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  EXPECT_TRUE(still_streaming);

  // Disabling the camera stops the runner via hot reload.
  json disabled = admin.get("/api/config").json_body().at("config");
  disabled["cameras"][0]["enabled"] = false;
  const Reply disabled_reply = admin.post("/api/config/apply", disabled);
  ASSERT_EQ(disabled_reply.status, 200) << disabled_reply.body;
  EXPECT_FALSE(admin.get("/api/cameras").json_body().at("cameras")[0].at("enabled").get<bool>());
  bool stopped = false;
  for (int attempt = 0; attempt < 40 && !stopped; ++attempt) {
    const Reply health = admin.get("/api/cameras/cam_1/health");
    if (health.status == 200) {
      const std::string state = health.json_body().value("state", "");
      if (state != "streaming") {
        stopped = true;
        break;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  EXPECT_TRUE(stopped);
}

}  // namespace
