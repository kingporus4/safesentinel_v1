#include "api/config_service.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/config.hpp"
#include "core/result.hpp"
#include "store/config_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"

namespace {

using nlohmann::json;
using nlohmann::ordered_json;
using sentinel::api::ConfigApplyResult;
using sentinel::api::ConfigService;
using sentinel::core::ErrorCode;
using sentinel::core::Status;
using sentinel::store::ConfigRepo;
using sentinel::store::ConfigVersionRecord;
using sentinel::store::Database;
using sentinel::store::migrate;

constexpr std::int64_t kNowMs = 1'767'268'800'000;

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

std::string read_text(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

json example_document() {
  const auto path =
      std::filesystem::path(SENTINEL_SOURCE_DIR) / "configs" / "sentinel.example.json";
  auto loaded = sentinel::core::config::load_and_validate(path);
  if (!loaded) {
    ADD_FAILURE() << "example config invalid: " << loaded.error().describe();
    return json::object();
  }
  return loaded.value();
}

// Example config with a literal webhook secret (so redaction/restore can be
// exercised) and a valid serialized form.
json document_with_literal_secret() {
  json document = example_document();
  json& webhook = document["alert_channels"]["webhook_erp"];
  webhook.erase("url_env");
  webhook.erase("secret_env");
  webhook["url"] = "http://127.0.0.1:9/hook";
  webhook["secret"] = "super-secret-value";
  return document;
}

class ConfigServiceTest : public ::testing::Test {
 protected:
  ConfigServiceTest() : dir_("config_service") {}

  void SetUp() override {
    auto opened = Database::open(dir_.path() / "sentinel.db");
    ASSERT_TRUE(opened.ok()) << opened.error().describe();
    db_ = std::make_unique<Database>(std::move(opened.value()));
    ASSERT_TRUE(migrate(*db_).ok());
    repo_ = std::make_unique<ConfigRepo>(*db_);
    config_path_ = dir_.path() / "site.json";
    data_dir_ = dir_.path() / "data";
    std::filesystem::create_directories(data_dir_);
    applied_documents = std::make_shared<std::vector<json>>();
  }

  void TearDown() override {
    service_.reset();
    repo_.reset();
    if (db_) {
      (void)db_->close();
      db_.reset();
    }
  }

  ConfigService::Options options(std::shared_ptr<bool> fail_apply = nullptr) {
    ConfigService::Options opts;
    opts.config_path = config_path_;
    opts.data_dir = data_dir_;
    auto applied = applied_documents;
    auto fail = fail_apply ? fail_apply : std::make_shared<bool>(false);
    opts.apply_fn = [applied, fail](const json& document) -> Status {
      if (*fail) {
        return Status::error(ErrorCode::internal_error, "reload failed", "test");
      }
      applied->push_back(document);
      return Status::success();
    };
    opts.now_utc_ms = [] { return kNowMs; };
    return opts;
  }

  void initialize_service(const json& initial = document_with_literal_secret(),
                          std::shared_ptr<bool> fail_apply = nullptr,
                          std::function<Status(const json&)> validate_fn = {}) {
    auto opts = options(std::move(fail_apply));
    opts.validate_fn = std::move(validate_fn);
    service_ = std::make_unique<ConfigService>(*repo_, std::move(opts));
    const auto version = service_->initialize(initial);
    ASSERT_TRUE(version.ok()) << version.error().describe();
    initialized_version_ = version.value();
  }

  TempDir dir_;
  std::filesystem::path config_path_;
  std::filesystem::path data_dir_;
  std::unique_ptr<Database> db_;
  std::unique_ptr<ConfigRepo> repo_;
  std::unique_ptr<ConfigService> service_;
  std::shared_ptr<std::vector<json>> applied_documents;
  int initialized_version_ = 0;
};

}  // namespace

TEST_F(ConfigServiceTest, InitializeRecordsVersionOneAndRedactedActiveConfig) {
  const json initial = document_with_literal_secret();
  initialize_service(initial);
  EXPECT_EQ(initialized_version_, 1);
  EXPECT_EQ(service_->version(), 1);

  const auto active_text = read_text(data_dir_ / "configs" / "active.json");
  ASSERT_FALSE(active_text.empty());
  EXPECT_EQ(active_text.find("super-secret-value"), std::string::npos);
  EXPECT_NE(active_text.find("***REDACTED***"), std::string::npos);
  EXPECT_TRUE(std::filesystem::exists(data_dir_ / "configs" / "history" / "v1.json"));
  EXPECT_NE(read_text(data_dir_ / "configs" / "history" / "v1.json")
                .find("super-secret-value"),
            std::string::npos);

  const auto history = service_->history(10);
  ASSERT_TRUE(history.ok());
  ASSERT_EQ(history.value().size(), 1U);
  EXPECT_EQ(history.value()[0].version, 1);
  EXPECT_EQ(history.value()[0].source, "file");
  EXPECT_EQ(history.value()[0].actor, "system");
  EXPECT_TRUE(history.value()[0].config_json.empty());  // list omits payload
  const auto stored = repo_->get_history(1);
  ASSERT_TRUE(stored.ok() && stored.value().has_value());
  EXPECT_EQ(stored.value()->config_json.find("super-secret-value"), std::string::npos);
  EXPECT_EQ(repo_->get_setting("config_version").value(), "1");

  // A second service instance on the same database does not duplicate v1.
  ConfigService second(*repo_, options());
  const auto version = second.initialize(initial);
  ASSERT_TRUE(version.ok());
  EXPECT_EQ(version.value(), 1);
  EXPECT_EQ(service_->history(10).value().size(), 1U);
}

TEST_F(ConfigServiceTest, ValidatesSchemaSemanticsAndRuntimeHook) {
  initialize_service();
  const auto valid = service_->validate(document_with_literal_secret());
  ASSERT_TRUE(valid.ok());
  EXPECT_TRUE(valid.value().at("ok").get<bool>());
  EXPECT_TRUE(valid.value().at("errors").empty());
  EXPECT_TRUE(valid.value().contains("warnings"));

  json invalid = document_with_literal_secret();
  invalid["runtime"]["evidence"]["disk_warn_ratio"] = 0.95;  // >= critical 0.90
  const auto report = service_->validate(invalid);
  ASSERT_TRUE(report.ok());
  EXPECT_FALSE(report.value().at("ok").get<bool>());
  ASSERT_FALSE(report.value().at("errors").empty());
  bool saw_disk_path = false;
  for (const auto& error : report.value().at("errors")) {
    if (error.value("path", "") == "/runtime/evidence/disk_warn_ratio") {
      saw_disk_path = true;
      EXPECT_EQ(error.value("code", ""), "invalid_value");
    }
  }
  EXPECT_TRUE(saw_disk_path);

  json schema_invalid = document_with_literal_secret();
  schema_invalid.erase("site");
  const auto schema_report = service_->validate(schema_invalid);
  ASSERT_TRUE(schema_report.ok());
  EXPECT_FALSE(schema_report.value().at("ok").get<bool>());
  EXPECT_FALSE(schema_report.value().at("errors").empty());

  // Non-object input never throws.
  const auto garbage = service_->validate(json::array());
  ASSERT_TRUE(garbage.ok());
  EXPECT_FALSE(garbage.value().at("ok").get<bool>());
}

TEST_F(ConfigServiceTest, ValidateHookFailuresAreReported) {
  initialize_service(document_with_literal_secret(), nullptr, [](const json&) {
    return Status::error(ErrorCode::validation_error, "model file missing", "runtime");
  });
  const auto report = service_->validate(document_with_literal_secret());
  ASSERT_TRUE(report.ok());
  EXPECT_FALSE(report.value().at("ok").get<bool>());
  ASSERT_FALSE(report.value().at("errors").empty());
  EXPECT_NE(report.value().at("errors")[0].value("message", "").find("model file missing"),
            std::string::npos);
}

TEST_F(ConfigServiceTest, DraftLifecycleRestoresRedactedSecrets) {
  initialize_service();
  EXPECT_FALSE(service_->draft().has_value());

  json redacted = service_->effective_redacted();
  EXPECT_EQ(redacted["alert_channels"]["webhook_erp"]["secret"], "***REDACTED***");
  EXPECT_EQ(redacted.dump().find("super-secret-value"), std::string::npos);
  redacted["site"]["name"] = "Draft Site Name";
  ASSERT_TRUE(service_->save_draft(redacted).ok());

  const auto draft = service_->draft();
  ASSERT_TRUE(draft.has_value());
  EXPECT_EQ((*draft)["site"]["name"], "Draft Site Name");
  EXPECT_EQ((*draft)["alert_channels"]["webhook_erp"]["secret"], "super-secret-value");
  const std::string draft_file = read_text(data_dir_ / "configs" / "draft.json");
  EXPECT_NE(draft_file.find("super-secret-value"), std::string::npos);

  ASSERT_TRUE(service_->clear_draft().ok());
  EXPECT_FALSE(service_->draft().has_value());
}

TEST_F(ConfigServiceTest, ApplyIncrementsVersionPersistsAndHotReloads) {
  initialize_service();
  json candidate = service_->effective_redacted();
  candidate["site"]["name"] = "New Site Name";
  json bad = candidate;
  bad["site"]["name"] = "Invalid";
  bad["runtime"]["evidence"]["disk_warn_ratio"] = 0.99;  // >= critical 0.90

  // Validation failure: nothing changes, apply_fn is not called.
  const ConfigApplyResult invalid_result = service_->apply(bad, "alice", "ui");
  EXPECT_FALSE(invalid_result.ok);
  EXPECT_EQ(invalid_result.error_code, ErrorCode::validation_error);
  EXPECT_FALSE(invalid_result.report.at("ok").get<bool>());
  EXPECT_FALSE(invalid_result.report.at("errors").empty());
  EXPECT_EQ(service_->version(), 1);
  EXPECT_TRUE(applied_documents->empty());
  EXPECT_EQ(service_->effective_document()["site"]["name"], "North Logistics Yard");

  // Hot-reload failure: nothing persists.
  auto fail_apply = std::make_shared<bool>(true);
  service_.reset();
  initialize_service(document_with_literal_secret(), fail_apply);
  const ConfigApplyResult failed_reload = service_->apply(candidate, "alice", "ui");
  EXPECT_FALSE(failed_reload.ok);
  EXPECT_NE(failed_reload.error.find("reload failed"), std::string::npos);
  EXPECT_EQ(service_->version(), 1);
  EXPECT_FALSE(std::filesystem::exists(config_path_));
  EXPECT_EQ(service_->history(10).value().size(), 1U);

  // Successful apply.
  *fail_apply = false;
  ASSERT_TRUE(service_->save_draft(candidate).ok());
  const ConfigApplyResult applied = service_->apply(candidate, "alice", "ui", "test change");
  ASSERT_TRUE(applied.ok) << applied.error;
  EXPECT_EQ(applied.version, 2);
  EXPECT_EQ(applied.source, "ui");
  EXPECT_EQ(service_->version(), 2);
  ASSERT_EQ(applied_documents->size(), 1U);
  const json& applied_doc = applied_documents->front();
  EXPECT_EQ(applied_doc["site"]["name"], "New Site Name");
  // The redacted secret marker was restored before validation/apply.
  EXPECT_EQ(applied_doc["alert_channels"]["webhook_erp"]["secret"], "super-secret-value");

  // Draft is cleared by a successful apply.
  EXPECT_FALSE(service_->draft().has_value());
  // Config file, active.json and version snapshot.
  const std::string config_text = read_text(config_path_);
  EXPECT_NE(config_text.find("New Site Name"), std::string::npos);
  EXPECT_NE(config_text.find("super-secret-value"), std::string::npos);
  const std::string active_text = read_text(data_dir_ / "configs" / "active.json");
  EXPECT_NE(active_text.find("New Site Name"), std::string::npos);
  EXPECT_EQ(active_text.find("super-secret-value"), std::string::npos);
  const std::string snapshot_text = read_text(data_dir_ / "configs" / "history" / "v2.json");
  EXPECT_NE(snapshot_text.find("super-secret-value"), std::string::npos);
  // Redacted history row.
  const auto stored = repo_->get_history(2);
  ASSERT_TRUE(stored.ok() && stored.value().has_value());
  EXPECT_EQ(stored.value()->actor, "alice");
  EXPECT_EQ(stored.value()->source, "ui");
  EXPECT_EQ(stored.value()->note, "test change");
  EXPECT_EQ(stored.value()->config_json.find("super-secret-value"), std::string::npos);
  EXPECT_NE(stored.value()->config_json.find("New Site Name"), std::string::npos);
  EXPECT_EQ(repo_->get_setting("config_version").value(), "2");
  // Redacted export.
  const std::string exported = service_->export_redacted_text();
  EXPECT_EQ(exported.find("super-secret-value"), std::string::npos);
  EXPECT_NE(exported.find("***REDACTED***"), std::string::npos);
  const json parsed_export = json::parse(exported);
  EXPECT_EQ(parsed_export["site"]["name"], "New Site Name");
}

TEST_F(ConfigServiceTest, RollbackReappliesPriorVersionAsNewVersion) {
  initialize_service();
  json candidate = service_->effective_redacted();
  candidate["site"]["name"] = "Second Name";
  const ConfigApplyResult second = service_->apply(candidate, "alice", "ui");
  ASSERT_TRUE(second.ok) << second.error;
  EXPECT_EQ(second.version, 2);

  const ConfigApplyResult rolled = service_->rollback(1, "bob");
  ASSERT_TRUE(rolled.ok) << rolled.error;
  EXPECT_EQ(rolled.version, 3);
  EXPECT_EQ(rolled.source, "rollback");
  EXPECT_EQ(service_->version(), 3);
  EXPECT_EQ(service_->effective_document()["site"]["name"], "North Logistics Yard");
  EXPECT_EQ(service_->effective_document()["alert_channels"]["webhook_erp"]["secret"],
            "super-secret-value");
  EXPECT_NE(read_text(config_path_).find("North Logistics Yard"), std::string::npos);
  const auto stored = repo_->get_history(3);
  ASSERT_TRUE(stored.ok() && stored.value().has_value());
  EXPECT_EQ(stored.value()->source, "rollback");
  EXPECT_EQ(stored.value()->actor, "bob");
  EXPECT_EQ(stored.value()->note, "rollback to version 1");
  EXPECT_EQ(stored.value()->config_json.find("super-secret-value"), std::string::npos);
  ASSERT_EQ(applied_documents->size(), 2U);
  EXPECT_EQ(applied_documents->back()["site"]["name"], "North Logistics Yard");

  const ConfigApplyResult missing = service_->rollback(99, "bob");
  EXPECT_FALSE(missing.ok);
  EXPECT_EQ(missing.error_code, ErrorCode::not_found);
  EXPECT_EQ(service_->version(), 3);

  // Fallback to the redacted DB history when the snapshot file is missing:
  // secrets are restored from the current effective configuration.
  std::filesystem::remove(data_dir_ / "configs" / "history" / "v1.json");
  const ConfigApplyResult fallback = service_->rollback(1, "bob");
  ASSERT_TRUE(fallback.ok) << fallback.error;
  EXPECT_EQ(service_->effective_document()["alert_channels"]["webhook_erp"]["secret"],
            "super-secret-value");
  EXPECT_EQ(applied_documents->back()["alert_channels"]["webhook_erp"]["secret"],
            "super-secret-value");
}

TEST_F(ConfigServiceTest, ImportAppliesWithImportSource) {
  initialize_service();
  json imported = document_with_literal_secret();
  imported["site"]["name"] = "Imported Site";
  const ConfigApplyResult result = service_->import_config(imported, "operator1");
  ASSERT_TRUE(result.ok) << result.error;
  EXPECT_EQ(result.version, 2);
  EXPECT_EQ(result.source, "import");
  const auto history = service_->history(10);
  ASSERT_TRUE(history.ok());
  ASSERT_EQ(history.value().size(), 2U);
  EXPECT_EQ(history.value()[0].version, 2);
  EXPECT_EQ(history.value()[0].source, "import");
  EXPECT_EQ(history.value()[0].actor, "operator1");
  EXPECT_EQ(service_->effective_document()["site"]["name"], "Imported Site");
}
