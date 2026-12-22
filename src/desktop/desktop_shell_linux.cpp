#include "desktop/desktop_shell_linux.hpp"

#include <gio/gio.h>
#include <gtk/gtk.h>
#include <gdk/gdkkeysyms.h>
#include <jsc/jsc.h>
#include <webkit2/webkit2.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/runtime.hpp"

namespace sentinel::desktop {
namespace {

using nlohmann::json;

constexpr char kAppTitle[] = "Safe Sentinel";
constexpr char kAppId[] = "org.safesentinel.Desktop";
constexpr char kAppIconName[] = "safe-sentinel";
constexpr char kMessageHandlerName[] = "safeSentinel";
constexpr gint kDefaultWindowWidth = 1440;
constexpr gint kDefaultWindowHeight = 900;
constexpr gint kMinWindowWidth = 900;
constexpr gint kMinWindowHeight = 600;
constexpr gint kWindowOffset = 32;
constexpr gint64 kNotifyDebounceUs = 1500 * 1000;
constexpr gint64 kNotifyDedupUs = 15000 * 1000;
constexpr std::size_t kMaxTokenBytes = 512;

std::string read_text_file(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return {};
  }
  std::ostringstream content;
  content << input.rdbuf();
  return content.str();
}

std::string trim_ascii(std::string_view text) {
  const auto not_space = [](char ch) {
    return ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n';
  };
  const auto first = std::find_if(text.begin(), text.end(), not_space);
  const auto last = std::find_if(text.rbegin(), text.rend(), not_space);
  if (first >= last.base()) {
    return {};
  }
  return std::string(first, last.base());
}

std::size_t utf8_prefix_bytes(const std::string& text, std::size_t max_chars) {
  std::size_t chars = 0;
  std::size_t index = 0;
  while (index < text.size() && chars < max_chars) {
    ++chars;
    ++index;
    while (index < text.size() && (static_cast<unsigned char>(text[index]) & 0xC0U) == 0x80U) {
      ++index;
    }
  }
  return index;
}

std::string truncate_utf8(const std::string& text, std::size_t max_chars) {
  if (max_chars == 0U) {
    return {};
  }
  std::size_t chars = 0;
  std::size_t index = 0;
  while (index < text.size()) {
    ++chars;
    ++index;
    while (index < text.size() && (static_cast<unsigned char>(text[index]) & 0xC0U) == 0x80U) {
      ++index;
    }
  }
  if (chars <= max_chars) {
    return text;
  }
  if (max_chars <= 3U) {
    return text.substr(0, utf8_prefix_bytes(text, max_chars));
  }
  return text.substr(0, utf8_prefix_bytes(text, max_chars - 3U)) + "...";
}

std::string compute_origin(const std::string& url) {
  const std::size_t scheme_end = url.find("://");
  if (scheme_end == std::string::npos) {
    return {};
  }
  const std::size_t authority_start = scheme_end + 3;
  const std::size_t path_start = url.find_first_of("/?#", authority_start);
  if (path_start == std::string::npos) {
    return url;
  }
  return url.substr(0, path_start);
}

bool same_origin(const std::string& origin, const std::string& uri) {
  if (origin.empty() || uri.size() < origin.size()) {
    return false;
  }
  for (std::size_t i = 0; i < origin.size(); ++i) {
    const auto left = static_cast<unsigned char>(origin[i]);
    const auto right = static_cast<unsigned char>(uri[i]);
    if (std::tolower(left) != std::tolower(right)) {
      return false;
    }
  }
  if (uri.size() == origin.size()) {
    return true;
  }
  const char next = uri[origin.size()];
  return next == '/' || next == '?' || next == '#';
}

std::string sanitize_file_name(const std::string& input) {
  std::string out;
  out.reserve(input.size());
  for (const char ch : input) {
    const auto byte = static_cast<unsigned char>(ch);
    if (byte < 0x20U || byte == 0x7FU || ch == '/' || ch == '\\') {
      out.push_back('_');
    } else {
      out.push_back(ch);
    }
  }
  const auto not_trim = [](char ch) { return ch != ' ' && ch != '\t' && ch != '.'; };
  while (!out.empty() && !not_trim(out.front())) {
    out.erase(out.begin());
  }
  while (!out.empty() && !not_trim(out.back())) {
    out.pop_back();
  }
  if (out.size() > 180U) {
    out.resize(180U);
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0U) == 0x80U) {
      out.pop_back();
    }
    if (!out.empty() && static_cast<unsigned char>(out.back()) >= 0xC0U) {
      out.pop_back();
    }
  }
  if (out.empty()) {
    out = "download";
  }
  return out;
}

std::filesystem::path executable_directory() {
  std::error_code ec;
  const std::filesystem::path resolved = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (!ec && !resolved.empty()) {
    return resolved.parent_path();
  }
  const std::filesystem::path cwd = std::filesystem::current_path(ec);
  return ec ? std::filesystem::path{} : cwd;
}

std::filesystem::path per_user_base_directory() {
  const gchar* data_dir = g_get_user_data_dir();
  if (data_dir != nullptr && data_dir[0] != '\0') {
    return std::filesystem::path(data_dir) / "SafeSentinel";
  }
  return executable_directory() / "SafeSentinel";
}

}  // namespace

class DesktopShell {
 public:
  explicit DesktopShell(const sentinel::app::CliOptions& options) : options_(options) {}

  ~DesktopShell() {
    if (runtime_ != nullptr) {
      runtime_->stop();
    }
  }

  DesktopShell(const DesktopShell&) = delete;
  DesktopShell& operator=(const DesktopShell&) = delete;

  int run();

 private:
  struct AppWindow {
    DesktopShell* shell = nullptr;
    GtkWidget* window = nullptr;
    GtkWidget* webview = nullptr;
    bool is_main = false;
    bool started_as_guard = false;
    bool failure_dialog_shown = false;
    bool kiosk = false;
    bool kiosk_saved_decorated = true;
    std::string initial_url;
  };

  static void on_activate(GApplication* application, gpointer user_data);
  static void on_guard_action(GSimpleAction* action, GVariant* parameter, gpointer user_data);
  static void on_window_destroyed(GtkWidget* widget, gpointer user_data);
  static gboolean on_main_delete_event(GtkWidget* widget, GdkEvent* event, gpointer user_data);
  static gboolean on_key_press(GtkWidget* widget, GdkEventKey* event, gpointer user_data);
  static void on_title_changed(GObject* object, GParamSpec* spec, gpointer user_data);
  static gboolean on_load_failed(WebKitWebView* webview, WebKitLoadEvent load_event,
                                 gchar* failing_uri, GError* error, gpointer user_data);
  static void on_load_changed(WebKitWebView* webview, WebKitLoadEvent load_event,
                              gpointer user_data);
  static gboolean on_permission_request(WebKitWebView* webview,
                                        WebKitPermissionRequest* request, gpointer user_data);
  static GtkWidget* on_create_web_view(WebKitWebView* webview,
                                       WebKitNavigationAction* navigation_action,
                                       gpointer user_data);
  static void on_web_process_terminated(WebKitWebView* webview,
                                        WebKitWebProcessTerminationReason reason,
                                        gpointer user_data);
  static void on_script_message(WebKitUserContentManager* manager, WebKitJavascriptResult* result,
                                gpointer user_data);
  static void on_download_started(WebKitWebContext* context, WebKitDownload* download,
                                  gpointer user_data);
  static gboolean on_download_decide_destination(WebKitDownload* download,
                                                 gchar* suggested_filename, gpointer user_data);

  void activate();
  bool prepare_backend(int& exit_code);
  void ensure_web_context();
  std::filesystem::path find_web_root() const;
  std::filesystem::path resolve_support_file(const std::filesystem::path& relative) const;
  bool seed_config_file() const;
  std::string read_attach_setup_token() const;

  AppWindow* open_app_window(const std::string& url, bool is_main, bool load_now,
                             WebKitWebView* related_view = nullptr);
  bool start_webview(AppWindow* window, WebKitWebView* related_view);
  void remove_window_by_widget(GtkWidget* widget);
  AppWindow* find_window_by_widget(GtkWidget* widget) const;
  void destroy_all_windows();

  void handle_load_failed(AppWindow* window, const GError* error);
  void handle_load_changed(AppWindow* window, WebKitLoadEvent load_event);
  void handle_title_changed(AppWindow* window);
  GtkWidget* handle_new_window(WebKitWebView* source_view,
                               WebKitNavigationAction* navigation_action);
  void handle_web_message(const std::string& text);
  void notify_alert(const std::string& event_id, const std::string& title,
                    const std::string& camera, const std::string& severity);
  std::string notification_id_for(const std::string& event_id) const;
  void handle_download_started(WebKitDownload* download);
  std::string download_destination(const std::string& suggested_filename) const;
  bool any_window_active() const;
  bool handle_key(GtkWidget* widget, GdkEventKey* event);

  void inject_setup_token(AppWindow* window) const;
  void show_setup_token_dialog_once(AppWindow* window);
  void show_fatal(const std::string& message) const;
  bool devtools_enabled() const;
  bool load_window_settings(int& x, int& y, int& w, int& h, bool& maximized) const;
  void save_window_settings() const;

  void show_main_window();
  void open_guard_window();
  void toggle_window_kiosk(AppWindow* window);
  void enter_kiosk(AppWindow* window);
  void leave_kiosk(AppWindow* window);
  bool is_same_origin(const std::string& uri) const;
  bool is_guard_url(const std::string& url) const;
  void quit();

  sentinel::app::CliOptions options_;
  GtkApplication* app_ = nullptr;
  WebKitWebContext* context_ = nullptr;
  std::unique_ptr<sentinel::app::Runtime> runtime_;
  std::vector<std::unique_ptr<AppWindow>> windows_;
  AppWindow* main_window_ = nullptr;

  bool attach_mode_ = false;
  bool activated_ = false;
  bool quitting_ = false;
  bool setup_dialog_shown_ = false;
  int exit_code_ = 0;

  std::filesystem::path exe_dir_;
  std::filesystem::path base_dir_;
  std::filesystem::path data_dir_;
  std::filesystem::path config_path_;
  std::filesystem::path webkit_dir_;
  std::filesystem::path settings_path_;

  std::string base_url_;
  std::string origin_;
  std::string setup_token_;
  std::string last_notify_event_;
  gint64 last_notify_tick_us_ = 0;
};

int DesktopShell::run() {
  g_set_application_name(kAppTitle);
  g_set_prgname("safe-sentinel-desktop");
  app_ = gtk_application_new(kAppId, static_cast<GApplicationFlags>(0));
  if (app_ == nullptr) {
    return sentinel::app::kExitStartupFailed;
  }
  g_signal_connect(app_, "activate", G_CALLBACK(on_activate), this);
  static const GActionEntry app_actions[] = {
      {"guard", on_guard_action, nullptr, nullptr, nullptr, {nullptr, nullptr, nullptr}},
  };
  g_action_map_add_action_entries(G_ACTION_MAP(app_), app_actions,
                                  static_cast<gint>(G_N_ELEMENTS(app_actions)), this);

  char program_name[] = "safe-sentinel-desktop";
  char* arguments[] = {program_name, nullptr};
  const int status = g_application_run(G_APPLICATION(app_), 1, arguments);
  (void)status;

  quitting_ = true;
  destroy_all_windows();
  if (runtime_ != nullptr) {
    runtime_->stop();
    runtime_.reset();
  }
  if (context_ != nullptr) {
    g_object_unref(context_);
    context_ = nullptr;
  }
  if (app_ != nullptr) {
    g_object_unref(app_);
    app_ = nullptr;
  }
  return exit_code_;
}

void DesktopShell::activate() {
  if (activated_) {
    show_main_window();
    return;
  }
  activated_ = true;
  int startup_exit = sentinel::app::kExitStartupFailed;
  if (!prepare_backend(startup_exit)) {
    exit_code_ = startup_exit;
    if (app_ != nullptr) {
      g_application_quit(G_APPLICATION(app_));
    }
    return;
  }
  AppWindow* main = open_app_window(base_url_ + "/", true, true);
  if (main == nullptr) {
    show_fatal("Could not create the Safe Sentinel window.");
    if (runtime_ != nullptr) {
      runtime_->stop();
      runtime_.reset();
    }
    exit_code_ = sentinel::app::kExitStartupFailed;
    if (app_ != nullptr) {
      g_application_quit(G_APPLICATION(app_));
    }
    return;
  }
  main_window_ = main;
  if (options_.kiosk) {
    enter_kiosk(main);
  }
}

bool DesktopShell::prepare_backend(int& exit_code) {
  exe_dir_ = executable_directory();
  base_dir_ = per_user_base_directory();
  settings_path_ = base_dir_ / "desktop.json";
  webkit_dir_ = base_dir_ / "webkit";
  std::error_code ec;
  std::filesystem::create_directories(base_dir_, ec);

  if (!options_.attach_url.empty()) {
    attach_mode_ = true;
    base_url_ = options_.attach_url;
    while (!base_url_.empty() && base_url_.back() == '/') {
      base_url_.pop_back();
    }
    origin_ = compute_origin(base_url_);
    if (base_url_.empty() || origin_.empty()) {
      show_fatal("The --attach URL is not valid.");
      exit_code = sentinel::app::kExitUsage;
      return false;
    }
    setup_token_ = read_attach_setup_token();
    ensure_web_context();
    return true;
  }

  data_dir_ = options_.data_explicit ? options_.data_dir : base_dir_ / "data";
  config_path_ = options_.config_explicit ? options_.config_path : base_dir_ / "sentinel.json";

  if (!options_.config_explicit) {
    std::error_code exists_ec;
    if (!std::filesystem::exists(config_path_, exists_ec) && !seed_config_file()) {
      show_fatal("Could not create the default configuration at " + config_path_.string() +
                 ".\n\nThe Safe Sentinel example configuration is missing from the installation.");
      exit_code = sentinel::app::kExitConfigInvalid;
      return false;
    }
  }

  const std::filesystem::path web_root = find_web_root();
  if (web_root.empty()) {
    show_fatal(
        "The Safe Sentinel web interface files (web/index.html) were not found next to the "
        "application. Reinstall Safe Sentinel.");
    exit_code = sentinel::app::kExitStartupFailed;
    return false;
  }

  sentinel::app::RuntimeOptions runtime_options;
  runtime_options.config_path = config_path_;
  runtime_options.data_dir = data_dir_;
  runtime_options.console_logging = false;
  runtime_options.http_enabled = true;
  runtime_options.bind_address = "127.0.0.1";
  runtime_options.http_port = 0;
  runtime_options.web_root = web_root;
  runtime_ = std::make_unique<sentinel::app::Runtime>(std::move(runtime_options));
  std::string error;
  int start_code = 0;
  if (!runtime_->start(error, start_code)) {
    show_fatal("Safe Sentinel could not start:\n\n" + truncate_utf8(error, 3000));
    exit_code = start_code == 0 ? sentinel::app::kExitStartupFailed : start_code;
    runtime_.reset();
    return false;
  }
  const int port = runtime_->http_port();
  if (port <= 0) {
    show_fatal("Safe Sentinel started but the local web server is not listening.");
    runtime_->stop();
    runtime_.reset();
    exit_code = sentinel::app::kExitStartupFailed;
    return false;
  }
  base_url_ = "http://127.0.0.1:" + std::to_string(port);
  origin_ = base_url_;
  setup_token_ = runtime_->setup_token();
  ensure_web_context();
  return true;
}

void DesktopShell::ensure_web_context() {
  if (context_ != nullptr) {
    return;
  }
  const std::filesystem::path cache_dir = base_dir_ / "webkit-cache";
  std::error_code ec;
  std::filesystem::create_directories(webkit_dir_, ec);
  std::filesystem::create_directories(cache_dir, ec);
  const std::string data_path = webkit_dir_.string();
  const std::string cache_path = cache_dir.string();
  WebKitWebsiteDataManager* manager = webkit_website_data_manager_new(
      "base-data-directory", data_path.c_str(), "base-cache-directory", cache_path.c_str(),
      nullptr);
  context_ = webkit_web_context_new_with_website_data_manager(manager);
  g_object_unref(manager);
  WebKitCookieManager* cookie_manager = webkit_web_context_get_cookie_manager(context_);
  const std::string cookie_path = (base_dir_ / "cookies.sqlite").string();
  (void)webkit_cookie_manager_set_persistent_storage(
      cookie_manager, cookie_path.c_str(), WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
  g_signal_connect(context_, "download-started", G_CALLBACK(on_download_started), this);
}

std::filesystem::path DesktopShell::find_web_root() const {
  std::vector<std::filesystem::path> candidates;
  std::error_code ec;
  const auto cwd = std::filesystem::current_path(ec);
  if (!ec) {
    candidates.push_back(cwd / "web");
  }
  if (!exe_dir_.empty()) {
    candidates.push_back(exe_dir_ / "web");
    candidates.push_back(exe_dir_ / ".." / "web");
    candidates.push_back(exe_dir_ / ".." / ".." / "web");
    candidates.push_back(exe_dir_ / ".." / ".." / ".." / "web");
  }
#ifdef SENTINEL_SOURCE_DIR
  candidates.push_back(std::filesystem::path(SENTINEL_SOURCE_DIR) / "web");
#endif
  for (const auto& candidate : candidates) {
    std::error_code check_ec;
    if (std::filesystem::is_regular_file(candidate / "index.html", check_ec)) {
      return candidate;
    }
  }
  return {};
}

std::filesystem::path DesktopShell::resolve_support_file(
    const std::filesystem::path& relative) const {
  std::vector<std::filesystem::path> candidates;
  if (!data_dir_.empty()) {
    candidates.push_back(data_dir_ / relative);
  }
  std::error_code ec;
  const auto cwd = std::filesystem::current_path(ec);
  if (!ec) {
    candidates.push_back(cwd / relative);
  }
  if (!exe_dir_.empty()) {
    candidates.push_back(exe_dir_ / relative);
    candidates.push_back(exe_dir_ / ".." / relative);
    candidates.push_back(exe_dir_ / ".." / ".." / relative);
    candidates.push_back(exe_dir_ / ".." / ".." / ".." / relative);
  }
#ifdef SENTINEL_SOURCE_DIR
  candidates.push_back(std::filesystem::path(SENTINEL_SOURCE_DIR) / relative);
#endif
  for (const auto& candidate : candidates) {
    std::error_code check_ec;
    if (std::filesystem::is_regular_file(candidate, check_ec)) {
      std::error_code abs_ec;
      const auto absolute = std::filesystem::absolute(candidate, abs_ec);
      return abs_ec ? candidate : absolute.lexically_normal();
    }
  }
  return {};
}

bool DesktopShell::seed_config_file() const {
  std::filesystem::path example;
  std::error_code ec;
  std::vector<std::filesystem::path> candidates;
  const auto cwd = std::filesystem::current_path(ec);
  if (!ec) {
    candidates.push_back(cwd / "configs" / "sentinel.example.json");
  }
  if (!exe_dir_.empty()) {
    candidates.push_back(exe_dir_ / "configs" / "sentinel.example.json");
    candidates.push_back(exe_dir_ / ".." / "configs" / "sentinel.example.json");
    candidates.push_back(exe_dir_ / ".." / ".." / "configs" / "sentinel.example.json");
    candidates.push_back(exe_dir_ / ".." / ".." / ".." / "configs" / "sentinel.example.json");
  }
#ifdef SENTINEL_SOURCE_DIR
  candidates.push_back(std::filesystem::path(SENTINEL_SOURCE_DIR) / "configs" /
                       "sentinel.example.json");
#endif
  for (const auto& candidate : candidates) {
    if (std::filesystem::is_regular_file(candidate, ec)) {
      example = candidate;
      break;
    }
  }
  if (example.empty()) {
    return false;
  }
  std::string text = read_text_file(example);
  if (text.empty()) {
    return false;
  }
  try {
    json document = json::parse(text);
    if (document.contains("models") && document.at("models").is_object()) {
      for (auto& entry : document.at("models").items()) {
        json& model = entry.value();
        if (!model.is_object() || !model.contains("path") || !model.at("path").is_string()) {
          continue;
        }
        const std::filesystem::path configured = model.at("path").get<std::string>();
        if (!configured.is_relative()) {
          continue;
        }
        const std::filesystem::path resolved = resolve_support_file(configured);
        if (!resolved.empty()) {
          model["path"] = resolved.generic_string();
        }
      }
    }
    text = document.dump(2) + "\n";
  } catch (const std::exception&) {
  }
  std::error_code dir_ec;
  if (!config_path_.parent_path().empty()) {
    std::filesystem::create_directories(config_path_.parent_path(), dir_ec);
  }
  std::ofstream output(config_path_, std::ios::binary | std::ios::trunc);
  if (!output) {
    return false;
  }
  output << text;
  return output.good();
}

std::string DesktopShell::read_attach_setup_token() const {
  const gchar* environment = g_getenv("SAFE_SENTINEL_SETUP_TOKEN");
  if (environment != nullptr && environment[0] != '\0') {
    const std::string token(environment);
    if (token.size() <= kMaxTokenBytes) {
      return token;
    }
  }
  const std::string text = read_text_file("/var/lib/safe-sentinel/setup-token.txt");
  if (text.empty() || text.size() > kMaxTokenBytes) {
    return {};
  }
  return trim_ascii(text);
}

bool DesktopShell::start_webview(AppWindow* window, WebKitWebView* related_view) {
  if (window == nullptr || window->window == nullptr) {
    return false;
  }
  GtkWidget* webview = nullptr;
  if (related_view != nullptr) {
    webview = webkit_web_view_new_with_related_view(related_view);
  } else {
    if (context_ == nullptr) {
      return false;
    }
    WebKitUserContentManager* manager = webkit_user_content_manager_new();
    g_signal_connect(manager, "script-message-received::safeSentinel", G_CALLBACK(on_script_message),
                     this);
    (void)webkit_user_content_manager_register_script_message_handler(manager,
                                                                       kMessageHandlerName);
    webview = GTK_WIDGET(g_object_new(WEBKIT_TYPE_WEB_VIEW, "web-context", context_,
                                      "user-content-manager", manager, nullptr));
    g_object_unref(manager);
    WebKitSettings* settings = webkit_web_view_get_settings(WEBKIT_WEB_VIEW(webview));
    if (settings != nullptr) {
      webkit_settings_set_enable_developer_extras(settings, devtools_enabled() ? TRUE : FALSE);
    }
    GdkRGBA background{15.0 / 255.0, 20.0 / 255.0, 25.0 / 255.0, 1.0};
    webkit_web_view_set_background_color(WEBKIT_WEB_VIEW(webview), &background);
  }
  if (webview == nullptr) {
    return false;
  }
  window->webview = webview;
  g_signal_connect(webview, "notify::title", G_CALLBACK(on_title_changed), window);
  g_signal_connect(webview, "load-failed", G_CALLBACK(on_load_failed), window);
  g_signal_connect(webview, "load-changed", G_CALLBACK(on_load_changed), window);
  g_signal_connect(webview, "permission-request", G_CALLBACK(on_permission_request), window);
  g_signal_connect(webview, "create", G_CALLBACK(on_create_web_view), window);
  g_signal_connect(webview, "web-process-terminated", G_CALLBACK(on_web_process_terminated),
                   window);
  g_signal_connect(webview, "key-press-event", G_CALLBACK(on_key_press), this);
  gtk_container_add(GTK_CONTAINER(window->window), webview);
  return true;
}

DesktopShell::AppWindow* DesktopShell::open_app_window(const std::string& url, bool is_main,
                                                       bool load_now,
                                                       WebKitWebView* related_view) {
  auto window = std::make_unique<AppWindow>();
  AppWindow* raw = window.get();
  raw->shell = this;
  raw->is_main = is_main;
  raw->started_as_guard = is_guard_url(url);
  raw->initial_url = url;

  GtkWidget* gtk_window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  raw->window = gtk_window;
  gtk_window_set_title(GTK_WINDOW(gtk_window), kAppTitle);
  gtk_window_set_icon_name(GTK_WINDOW(gtk_window), kAppIconName);
  gtk_window_set_default_size(GTK_WINDOW(gtk_window), kDefaultWindowWidth, kDefaultWindowHeight);
  GdkGeometry hints{};
  hints.min_width = kMinWindowWidth;
  hints.min_height = kMinWindowHeight;
  gtk_window_set_geometry_hints(GTK_WINDOW(gtk_window), nullptr, &hints, GDK_HINT_MIN_SIZE);

  bool maximized = false;
  if (is_main) {
    int x = 0;
    int y = 0;
    int width = kDefaultWindowWidth;
    int height = kDefaultWindowHeight;
    if (load_window_settings(x, y, width, height, maximized)) {
      gtk_window_set_default_size(GTK_WINDOW(gtk_window), width, height);
      gtk_window_move(GTK_WINDOW(gtk_window), x, y);
    }
  } else if (main_window_ != nullptr && main_window_->window != nullptr) {
    int anchor_width = 0;
    int anchor_height = 0;
    int anchor_x = 0;
    int anchor_y = 0;
    gtk_window_get_size(GTK_WINDOW(main_window_->window), &anchor_width, &anchor_height);
    gtk_window_get_position(GTK_WINDOW(main_window_->window), &anchor_x, &anchor_y);
    if (anchor_width >= kMinWindowWidth && anchor_height >= kMinWindowHeight) {
      gtk_window_set_default_size(GTK_WINDOW(gtk_window), anchor_width, anchor_height);
    }
    gtk_window_move(GTK_WINDOW(gtk_window), anchor_x + kWindowOffset, anchor_y + kWindowOffset);
  }

  g_signal_connect(gtk_window, "destroy", G_CALLBACK(on_window_destroyed), this);
  if (is_main) {
    g_signal_connect(gtk_window, "delete-event", G_CALLBACK(on_main_delete_event), this);
  }
  g_signal_connect(gtk_window, "key-press-event", G_CALLBACK(on_key_press), this);

  if (!start_webview(raw, related_view)) {
    gtk_widget_destroy(gtk_window);
    return nullptr;
  }
  windows_.push_back(std::move(window));
  gtk_widget_show_all(gtk_window);
  if (is_main && maximized) {
    gtk_window_maximize(GTK_WINDOW(gtk_window));
  }
  if (load_now) {
    webkit_web_view_load_uri(WEBKIT_WEB_VIEW(raw->webview), url.c_str());
  }
  return raw;
}

void DesktopShell::remove_window_by_widget(GtkWidget* widget) {
  for (auto it = windows_.begin(); it != windows_.end(); ++it) {
    if (it->get()->window == widget) {
      AppWindow* window = it->get();
      if (window->webview != nullptr) {
        (void)g_signal_handlers_disconnect_by_data(window->webview, window);
        (void)g_signal_handlers_disconnect_by_data(window->webview, this);
      }
      if (main_window_ == window) {
        main_window_ = nullptr;
      }
      windows_.erase(it);
      return;
    }
  }
}

DesktopShell::AppWindow* DesktopShell::find_window_by_widget(GtkWidget* widget) const {
  for (const auto& window : windows_) {
    if (window->window == widget || window->webview == widget) {
      return window.get();
    }
  }
  return nullptr;
}

void DesktopShell::destroy_all_windows() {
  std::vector<GtkWidget*> handles;
  handles.reserve(windows_.size());
  for (const auto& window : windows_) {
    if (window->window != nullptr) {
      handles.push_back(window->window);
    }
  }
  for (GtkWidget* widget : handles) {
    gtk_widget_destroy(widget);
  }
  windows_.clear();
  main_window_ = nullptr;
}

void DesktopShell::handle_load_failed(AppWindow* window, const GError* error) {
  if (window == nullptr || window->shell == nullptr || window->failure_dialog_shown ||
      window->shell->quitting_) {
    return;
  }
  if (error != nullptr &&
      (g_error_matches(error, WEBKIT_NETWORK_ERROR, WEBKIT_NETWORK_ERROR_CANCELLED) ||
       g_error_matches(error, WEBKIT_POLICY_ERROR,
                       WEBKIT_POLICY_ERROR_FRAME_LOAD_INTERRUPTED_BY_POLICY_CHANGE))) {
    return;
  }
  window->failure_dialog_shown = true;
  const std::string detail = attach_mode_
                                 ? "Check that the Safe Sentinel service is running and "
                                   "reachable, then try again."
                                 : "The embedded engine did not respond. Try restarting "
                                   "Safe Sentinel.";
  std::string message = "The Safe Sentinel page could not be loaded";
  if (error != nullptr && error->message != nullptr) {
    message += " (" + std::string(error->message) + ")";
  }
  message += ".\n\n" + detail;
  GtkWidget* dialog = gtk_message_dialog_new(
      GTK_WINDOW(window->window),
      static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
      GTK_MESSAGE_WARNING, GTK_BUTTONS_OK, "%s", kAppTitle);
  gtk_window_set_title(GTK_WINDOW(dialog), kAppTitle);
  gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", message.c_str());
  (void)gtk_dialog_run(GTK_DIALOG(dialog));
  gtk_widget_destroy(dialog);
}

void DesktopShell::handle_load_changed(AppWindow* window, WebKitLoadEvent load_event) {
  if (load_event != WEBKIT_LOAD_FINISHED || window == nullptr || !window->is_main || quitting_) {
    return;
  }
  inject_setup_token(window);
  show_setup_token_dialog_once(window);
}

void DesktopShell::handle_title_changed(AppWindow* window) {
  if (window == nullptr || window->window == nullptr || window->webview == nullptr) {
    return;
  }
  const gchar* title = webkit_web_view_get_title(WEBKIT_WEB_VIEW(window->webview));
  if (title != nullptr && title[0] != '\0') {
    gtk_window_set_title(GTK_WINDOW(window->window), title);
  }
}

GtkWidget* DesktopShell::handle_new_window(WebKitWebView* source_view,
                                           WebKitNavigationAction* navigation_action) {
  if (navigation_action == nullptr) {
    return nullptr;
  }
  WebKitURIRequest* request = webkit_navigation_action_get_request(navigation_action);
  if (request == nullptr) {
    return nullptr;
  }
  const gchar* uri = webkit_uri_request_get_uri(request);
  if (uri == nullptr || uri[0] == '\0') {
    return nullptr;
  }
  const std::string target(uri);
  if (is_same_origin(target)) {
    WebKitWebView* related = source_view;
    if (related == nullptr) {
      for (const auto& window : windows_) {
        if (window->is_main && window->webview != nullptr) {
          related = WEBKIT_WEB_VIEW(window->webview);
          break;
        }
      }
    }
    AppWindow* window = open_app_window(target, false, false, related);
    return window != nullptr ? window->webview : nullptr;
  }
  if (target.rfind("http://", 0) == 0 || target.rfind("https://", 0) == 0 ||
      target.rfind("mailto:", 0) == 0) {
    (void)g_app_info_launch_default_for_uri(target.c_str(), nullptr, nullptr);
  }
  return nullptr;
}

void DesktopShell::handle_web_message(const std::string& text) {
  try {
    const json message = json::parse(text);
    if (!message.is_object()) {
      return;
    }
    if (message.value("type", std::string{}) == "notify") {
      notify_alert(message.value("event_id", std::string{}), message.value("title", std::string{}),
                   message.value("camera", std::string{}), message.value("severity", std::string{}));
    }
  } catch (const std::exception&) {
  }
}

std::string DesktopShell::notification_id_for(const std::string& event_id) const {
  if (event_id.empty() || event_id.size() > 192U) {
    return "safe-sentinel-alert";
  }
  for (const char ch : event_id) {
    const auto byte = static_cast<unsigned char>(ch);
    const bool allowed = (byte >= '0' && byte <= '9') || (byte >= 'A' && byte <= 'Z') ||
                         (byte >= 'a' && byte <= 'z') || ch == '_' || ch == '-' || ch == '.';
    if (!allowed) {
      return "safe-sentinel-alert";
    }
  }
  return event_id;
}

bool DesktopShell::any_window_active() const {
  for (const auto& window : windows_) {
    if (window->window != nullptr && gtk_widget_get_visible(window->window) &&
        gtk_window_is_active(GTK_WINDOW(window->window))) {
      return true;
    }
  }
  return false;
}

void DesktopShell::notify_alert(const std::string& event_id, const std::string& title,
                                const std::string& camera, const std::string& severity) {
  if (app_ == nullptr || !g_application_get_is_registered(G_APPLICATION(app_))) {
    return;
  }
  if (any_window_active()) {
    return;
  }
  const gint64 now = g_get_monotonic_time();
  if (!event_id.empty() && event_id == last_notify_event_ &&
      now - last_notify_tick_us_ < kNotifyDedupUs) {
    return;
  }
  if (now - last_notify_tick_us_ < kNotifyDebounceUs) {
    return;
  }
  std::string level = severity;
  std::string heading = kAppTitle;
  if (!level.empty()) {
    level[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(level[0])));
    heading += " - " + level + " alert";
  } else {
    heading += " alert";
  }
  std::string body = title;
  if (!camera.empty()) {
    if (!body.empty()) {
      body += " - ";
    }
    body += camera;
  }
  if (body.empty()) {
    body = "New event needs review.";
  }
  GNotification* notification = g_notification_new(truncate_utf8(heading, 60).c_str());
  g_notification_set_body(notification, truncate_utf8(body, 220).c_str());
  g_notification_set_default_action(notification, "app.guard");
  const std::string notification_id = notification_id_for(event_id);
  g_application_send_notification(G_APPLICATION(app_), notification_id.c_str(), notification);
  g_object_unref(notification);
  last_notify_event_ = event_id;
  last_notify_tick_us_ = now;
}

void DesktopShell::handle_download_started(WebKitDownload* download) {
  g_signal_connect(download, "decide-destination", G_CALLBACK(on_download_decide_destination),
                   this);
}

std::string DesktopShell::download_destination(const std::string& suggested_filename) const {
  std::filesystem::path directory;
  const gchar* special = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
  if (special != nullptr && special[0] != '\0') {
    directory = special;
  } else {
    const gchar* home = g_get_home_dir();
    if (home != nullptr && home[0] != '\0') {
      directory = std::filesystem::path(home) / "Downloads";
    }
  }
  if (directory.empty()) {
    const gchar* temp = g_get_tmp_dir();
    directory = (temp != nullptr && temp[0] != '\0') ? std::filesystem::path(temp)
                                                      : std::filesystem::path("/tmp");
  }
  std::error_code ec;
  std::filesystem::create_directories(directory, ec);
  const std::string name =
      sanitize_file_name(suggested_filename.empty() ? std::string("download") : suggested_filename);
  std::filesystem::path candidate = directory / name;
  if (std::filesystem::exists(candidate, ec)) {
    const std::filesystem::path original(name);
    const std::string stem = original.stem().string();
    const std::string extension = original.extension().string();
    for (int i = 1; i < 10000; ++i) {
      candidate = directory / (stem + " (" + std::to_string(i) + ")" + extension);
      if (!std::filesystem::exists(candidate, ec)) {
        break;
      }
    }
  }
  return candidate.string();
}

bool DesktopShell::handle_key(GtkWidget* widget, GdkEventKey* event) {
  if (event == nullptr) {
    return false;
  }
  AppWindow* window = find_window_by_widget(widget);
  if (window == nullptr) {
    return false;
  }
  if (event->keyval == GDK_KEY_F11) {
    toggle_window_kiosk(window);
    return true;
  }
  if (event->keyval == GDK_KEY_Escape && window->kiosk) {
    leave_kiosk(window);
    return true;
  }
  return false;
}

void DesktopShell::inject_setup_token(AppWindow* window) const {
  if (setup_token_.empty() || window == nullptr || window->webview == nullptr) {
    return;
  }
  const std::string token_json = json(setup_token_).dump();
  const std::string script =
      "(function(){try{var el=document.getElementById('setup-token');if(el&&!el.value){"
      "el.value=" +
      token_json +
      ";el.dispatchEvent(new Event('input',{bubbles:true}));}}catch(e){}})();";
  webkit_web_view_evaluate_javascript(WEBKIT_WEB_VIEW(window->webview), script.c_str(),
                                      static_cast<gssize>(script.size()), nullptr, nullptr, nullptr,
                                      nullptr, nullptr);
}

void DesktopShell::show_setup_token_dialog_once(AppWindow* window) {
  if (setup_token_.empty() || setup_dialog_shown_ || window == nullptr ||
      window->window == nullptr) {
    return;
  }
  setup_dialog_shown_ = true;
  GtkWidget* dialog = gtk_message_dialog_new(
      GTK_WINDOW(window->window),
      static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
      GTK_MESSAGE_INFO, GTK_BUTTONS_OK, "%s", "Welcome to Safe Sentinel.");
  gtk_window_set_title(GTK_WINDOW(dialog), "Safe Sentinel - First-run setup");
  const std::string text =
      "First-run setup token:\n\n    " + setup_token_ +
      "\n\nUse this token to create the administrator account. It is filled in automatically on "
      "the setup page.";
  gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", text.c_str());
  (void)gtk_dialog_run(GTK_DIALOG(dialog));
  gtk_widget_destroy(dialog);
}

void DesktopShell::show_fatal(const std::string& message) const {
  GtkWidget* dialog = gtk_message_dialog_new(nullptr, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR,
                                             GTK_BUTTONS_OK, "%s", kAppTitle);
  gtk_window_set_title(GTK_WINDOW(dialog), kAppTitle);
  gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", message.c_str());
  (void)gtk_dialog_run(GTK_DIALOG(dialog));
  gtk_widget_destroy(dialog);
}

bool DesktopShell::devtools_enabled() const {
  const gchar* value = g_getenv("SAFE_SENTINEL_DESKTOP_DEVTOOLS");
  if (value == nullptr || value[0] == '\0') {
    return false;
  }
  return value[0] == '1' || value[0] == 'y' || value[0] == 'Y';
}

bool DesktopShell::load_window_settings(int& x, int& y, int& w, int& h, bool& maximized) const {
  const std::string text = read_text_file(settings_path_);
  if (text.empty()) {
    return false;
  }
  try {
    const json root = json::parse(text);
    if (!root.contains("window") || !root.at("window").is_object()) {
      return false;
    }
    const json& window = root.at("window");
    if (!window.contains("x") || !window.contains("y") || !window.contains("width") ||
        !window.contains("height")) {
      return false;
    }
    const int sx = window.at("x").get<int>();
    const int sy = window.at("y").get<int>();
    const int sw = window.at("width").get<int>();
    const int sh = window.at("height").get<int>();
    if (sw < 800 || sh < 600 || sw > 20000 || sh > 20000) {
      return false;
    }
    x = sx;
    y = sy;
    w = sw;
    h = sh;
    maximized = window.value("maximized", false);
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

void DesktopShell::save_window_settings() const {
  AppWindow* main = main_window_;
  if (main == nullptr || main->window == nullptr || main->kiosk) {
    return;
  }
  gint x = 0;
  gint y = 0;
  gint width = 0;
  gint height = 0;
  gtk_window_get_position(GTK_WINDOW(main->window), &x, &y);
  gtk_window_get_size(GTK_WINDOW(main->window), &width, &height);
  const bool maximized = gtk_window_is_maximized(GTK_WINDOW(main->window)) != FALSE;
  if (width < 400 || height < 300 || width > 20000 || height > 20000) {
    return;
  }
  json root = json::object();
  const std::string existing = read_text_file(settings_path_);
  if (!existing.empty()) {
    try {
      const json parsed = json::parse(existing);
      if (parsed.is_object()) {
        root = parsed;
      }
    } catch (const std::exception&) {
    }
  }
  root["window"] = {{"x", static_cast<int>(x)},
                    {"y", static_cast<int>(y)},
                    {"width", static_cast<int>(width)},
                    {"height", static_cast<int>(height)},
                    {"maximized", maximized}};
  std::error_code ec;
  std::filesystem::create_directories(settings_path_.parent_path(), ec);
  std::ofstream output(settings_path_, std::ios::binary | std::ios::trunc);
  if (output) {
    output << root.dump(2) << "\n";
  }
}

void DesktopShell::show_main_window() {
  if (main_window_ == nullptr || main_window_->window == nullptr) {
    return;
  }
  gtk_window_present(GTK_WINDOW(main_window_->window));
  if (main_window_->webview != nullptr) {
    gtk_widget_grab_focus(main_window_->webview);
  }
}

void DesktopShell::open_guard_window() {
  for (const auto& window : windows_) {
    if (window->started_as_guard && window->window != nullptr) {
      gtk_window_present(GTK_WINDOW(window->window));
      if (window->webview != nullptr) {
        gtk_widget_grab_focus(window->webview);
      }
      return;
    }
  }
  open_app_window(base_url_ + "/guard", false, true);
}

void DesktopShell::toggle_window_kiosk(AppWindow* window) {
  if (window == nullptr) {
    return;
  }
  if (window->kiosk) {
    leave_kiosk(window);
  } else {
    enter_kiosk(window);
  }
}

void DesktopShell::enter_kiosk(AppWindow* window) {
  if (window == nullptr || window->window == nullptr || window->kiosk) {
    return;
  }
  window->kiosk_saved_decorated = gtk_window_get_decorated(GTK_WINDOW(window->window)) != FALSE;
  window->kiosk = true;
  gtk_window_set_decorated(GTK_WINDOW(window->window), FALSE);
  gtk_window_fullscreen(GTK_WINDOW(window->window));
  gtk_window_present(GTK_WINDOW(window->window));
  if (window->webview != nullptr) {
    gtk_widget_grab_focus(window->webview);
  }
}

void DesktopShell::leave_kiosk(AppWindow* window) {
  if (window == nullptr || window->window == nullptr || !window->kiosk) {
    return;
  }
  window->kiosk = false;
  gtk_window_unfullscreen(GTK_WINDOW(window->window));
  gtk_window_set_decorated(GTK_WINDOW(window->window),
                           window->kiosk_saved_decorated ? TRUE : FALSE);
  gtk_window_present(GTK_WINDOW(window->window));
  if (window->webview != nullptr) {
    gtk_widget_grab_focus(window->webview);
  }
}

bool DesktopShell::is_same_origin(const std::string& uri) const {
  return same_origin(origin_, uri);
}

bool DesktopShell::is_guard_url(const std::string& url) const {
  if (!is_same_origin(url)) {
    return false;
  }
  return url.compare(origin_.size(), 6, "/guard") == 0;
}

void DesktopShell::quit() {
  if (quitting_) {
    return;
  }
  quitting_ = true;
  save_window_settings();
  destroy_all_windows();
  if (runtime_ != nullptr) {
    runtime_->stop();
    runtime_.reset();
  }
  if (app_ != nullptr) {
    g_application_quit(G_APPLICATION(app_));
  }
}

void DesktopShell::on_activate(GApplication* application, gpointer user_data) {
  (void)application;
  auto* shell = static_cast<DesktopShell*>(user_data);
  if (shell != nullptr) {
    shell->activate();
  }
}

void DesktopShell::on_guard_action(GSimpleAction* action, GVariant* parameter,
                                   gpointer user_data) {
  (void)action;
  (void)parameter;
  auto* shell = static_cast<DesktopShell*>(user_data);
  if (shell != nullptr) {
    shell->open_guard_window();
  }
}

void DesktopShell::on_window_destroyed(GtkWidget* widget, gpointer user_data) {
  auto* shell = static_cast<DesktopShell*>(user_data);
  if (shell != nullptr) {
    shell->remove_window_by_widget(widget);
  }
}

gboolean DesktopShell::on_main_delete_event(GtkWidget* widget, GdkEvent* event,
                                            gpointer user_data) {
  (void)widget;
  (void)event;
  auto* shell = static_cast<DesktopShell*>(user_data);
  if (shell != nullptr) {
    shell->quit();
  }
  return TRUE;
}

gboolean DesktopShell::on_key_press(GtkWidget* widget, GdkEventKey* event, gpointer user_data) {
  auto* shell = static_cast<DesktopShell*>(user_data);
  return (shell != nullptr && shell->handle_key(widget, event)) ? TRUE : FALSE;
}

void DesktopShell::on_title_changed(GObject* object, GParamSpec* spec, gpointer user_data) {
  (void)object;
  (void)spec;
  auto* window = static_cast<AppWindow*>(user_data);
  if (window != nullptr && window->shell != nullptr) {
    window->shell->handle_title_changed(window);
  }
}

gboolean DesktopShell::on_load_failed(WebKitWebView* webview, WebKitLoadEvent load_event,
                                      gchar* failing_uri, GError* error, gpointer user_data) {
  (void)webview;
  (void)load_event;
  (void)failing_uri;
  auto* window = static_cast<AppWindow*>(user_data);
  if (window != nullptr && window->shell != nullptr) {
    window->shell->handle_load_failed(window, error);
  }
  return FALSE;
}

void DesktopShell::on_load_changed(WebKitWebView* webview, WebKitLoadEvent load_event,
                                   gpointer user_data) {
  (void)webview;
  auto* window = static_cast<AppWindow*>(user_data);
  if (window != nullptr && window->shell != nullptr) {
    window->shell->handle_load_changed(window, load_event);
  }
}

gboolean DesktopShell::on_permission_request(WebKitWebView* webview,
                                             WebKitPermissionRequest* request,
                                             gpointer user_data) {
  (void)webview;
  (void)user_data;
  if (request != nullptr) {
    webkit_permission_request_deny(request);
  }
  return TRUE;
}

GtkWidget* DesktopShell::on_create_web_view(WebKitWebView* webview,
                                            WebKitNavigationAction* navigation_action,
                                            gpointer user_data) {
  auto* window = static_cast<AppWindow*>(user_data);
  if (window == nullptr || window->shell == nullptr) {
    return nullptr;
  }
  return window->shell->handle_new_window(webview, navigation_action);
}

void DesktopShell::on_web_process_terminated(WebKitWebView* webview,
                                             WebKitWebProcessTerminationReason reason,
                                             gpointer user_data) {
  (void)user_data;
  if (reason == WEBKIT_WEB_PROCESS_TERMINATED_BY_API || webview == nullptr) {
    return;
  }
  webkit_web_view_reload(webview);
}

void DesktopShell::on_script_message(WebKitUserContentManager* manager,
                                     WebKitJavascriptResult* result, gpointer user_data) {
  (void)manager;
  auto* shell = static_cast<DesktopShell*>(user_data);
  if (shell == nullptr || result == nullptr) {
    return;
  }
  JSCValue* value = webkit_javascript_result_get_js_value(result);
  if (value == nullptr || !jsc_value_is_string(value)) {
    return;
  }
  gchar* text = jsc_value_to_string(value);
  if (text != nullptr) {
    shell->handle_web_message(text);
    g_free(text);
  }
}

void DesktopShell::on_download_started(WebKitWebContext* context, WebKitDownload* download,
                                       gpointer user_data) {
  (void)context;
  auto* shell = static_cast<DesktopShell*>(user_data);
  if (shell != nullptr && download != nullptr) {
    shell->handle_download_started(download);
  }
}

gboolean DesktopShell::on_download_decide_destination(WebKitDownload* download,
                                                      gchar* suggested_filename,
                                                      gpointer user_data) {
  auto* shell = static_cast<DesktopShell*>(user_data);
  if (shell == nullptr || download == nullptr) {
    return FALSE;
  }
  const std::string suggested =
      suggested_filename != nullptr ? std::string(suggested_filename) : std::string();
  const std::string path = shell->download_destination(suggested);
  if (path.empty()) {
    return FALSE;
  }
  gchar* uri = g_filename_to_uri(path.c_str(), nullptr, nullptr);
  if (uri == nullptr) {
    return FALSE;
  }
  webkit_download_set_destination(download, uri);
  g_free(uri);
  return TRUE;
}

int run_desktop_shell(const sentinel::app::CliOptions& options) {
  if (!gtk_init_check(nullptr, nullptr)) {
    std::fprintf(stderr,
                 "safe-sentinel-desktop: cannot open a graphical display (DISPLAY/WAYLAND_DISPLAY "
                 "is not available).\n");
    return sentinel::app::kExitStartupFailed;
  }
  DesktopShell shell(options);
  return shell.run();
}

}  // namespace sentinel::desktop
