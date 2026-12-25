#include "desktop/desktop_shell.hpp"

#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>
#include <cwctype>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#ifndef interface
#define interface struct
#endif
#ifndef MIDL_INTERFACE
#define MIDL_INTERFACE(x) struct
#endif

#include "WebView2.h"
#include "app/runtime.hpp"
#include "desktop/desktop_util.hpp"
#include "desktop/resource.hpp"
#include "desktop/tray.hpp"
#include "desktop/webview_host.hpp"

namespace sentinel::desktop {

class DesktopShell;

namespace {

using nlohmann::json;

constexpr wchar_t kWindowClassName[] = L"SafeSentinelDesktopWindow";
constexpr wchar_t kMutexName[] = L"Local\\SafeSentinelDesktopSingleInstance";
constexpr UINT kMsgActivate = WM_APP + 0x41;
constexpr UINT kMsgTrayIcon = WM_APP + 0x42;
constexpr UINT kMsgWebviewFailed = WM_APP + 0x43;
constexpr UINT kMsgProcessFailed = WM_APP + 0x44;
constexpr UINT kMsgToggleKiosk = WM_APP + 0x45;
constexpr UINT kMsgExitKiosk = WM_APP + 0x46;
constexpr UINT kMsgWindowMinimize = WM_APP + 0x47;
constexpr UINT kMsgWindowToggleMaximize = WM_APP + 0x48;
constexpr UINT kMsgWindowDrag = WM_APP + 0x49;
constexpr UINT kTrayIconId = 1;
constexpr UINT kMenuOpen = 1;
constexpr UINT kMenuGuard = 2;
constexpr UINT kMenuKiosk = 3;
constexpr UINT kMenuQuit = 4;
constexpr ULONGLONG kNotifyDebounceMs = 1500;
constexpr ULONGLONG kNotifyDedupMs = 15000;
constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
constexpr DWORD kDwmwaUseImmersiveDarkModeLegacy = 19;
constexpr wchar_t kAppTitle[] = L"Safe Sentinel";

struct AppWindow {
  DesktopShell* shell = nullptr;
  HWND hwnd = nullptr;
  WebViewHost webview;
  bool is_main = false;
  bool closing = false;
  bool started_as_guard = false;
  bool failure_dialog_shown = false;
  std::wstring initial_url;
  bool kiosk = false;
  WINDOWPLACEMENT kiosk_saved_placement{};
  LONG_PTR kiosk_saved_style = 0;
};

int scale_for_dpi(int value, UINT dpi) { return MulDiv(value, static_cast<int>(dpi), 96); }

std::wstring compute_origin(const std::wstring& url) {
  const std::size_t scheme_end = url.find(L"://");
  if (scheme_end == std::wstring::npos) {
    return {};
  }
  const std::size_t authority_start = scheme_end + 3;
  const std::size_t path_start = url.find_first_of(L"/?#", authority_start);
  if (path_start == std::wstring::npos) {
    return url;
  }
  return url.substr(0, path_start);
}

std::wstring trim_ascii(std::string text) {
  const auto not_space = [](char ch) {
    return ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n';
  };
  const auto first = std::find_if(text.begin(), text.end(), not_space);
  const auto last = std::find_if(text.rbegin(), text.rend(), not_space);
  if (first >= last.base()) {
    return {};
  }
  return widen(std::string(first, last.base()));
}

std::string read_text_file(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return {};
  }
  return std::string((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
}

void apply_dark_title_bar(HWND hwnd) {
  const BOOL dark = TRUE;
  if (FAILED(DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark)))) {
    DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkModeLegacy, &dark, sizeof(dark));
  }
}

}  // namespace

class DesktopShell {
 public:
  DesktopShell(HINSTANCE instance, const sentinel::app::CliOptions& options)
      : instance_(instance), options_(options) {}

  ~DesktopShell() {
    if (runtime_ != nullptr) {
      runtime_->stop();
    }
    if (icon_big_ != nullptr) {
      DestroyIcon(icon_big_);
    }
    if (icon_small_ != nullptr) {
      DestroyIcon(icon_small_);
    }
    if (background_brush_ != nullptr) {
      DeleteObject(background_brush_);
    }
    if (window_class_ != 0) {
      UnregisterClassW(kWindowClassName, instance_);
    }
    if (single_instance_mutex_ != nullptr) {
      CloseHandle(single_instance_mutex_);
    }
  }

  DesktopShell(const DesktopShell&) = delete;
  DesktopShell& operator=(const DesktopShell&) = delete;

  int run() {
    taskbar_created_message_ = RegisterWindowMessageW(L"TaskbarCreated");
    single_instance_mutex_ = CreateMutexW(nullptr, TRUE, kMutexName);
    if (single_instance_mutex_ != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
      const HWND existing = FindWindowW(kWindowClassName, nullptr);
      if (existing != nullptr) {
        PostMessageW(existing, kMsgActivate, 0, 0);
      }
      return 0;
    }

    const HRESULT com_result =
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool com_initialized = SUCCEEDED(com_result);

    if (!register_window_class()) {
      show_fatal(L"Could not register the Safe Sentinel window class.");
      if (com_initialized) {
        CoUninitialize();
      }
      return 4;
    }

    int startup_exit = 0;
    if (!prepare_backend(startup_exit)) {
      if (com_initialized) {
        CoUninitialize();
      }
      return startup_exit == 0 ? 4 : startup_exit;
    }

    AppWindow* main = open_app_window(base_url_ + L"/", /*is_main=*/true, /*show=*/true);
    if (main == nullptr) {
      show_fatal(L"Could not create the Safe Sentinel window.");
      if (runtime_ != nullptr) {
        runtime_->stop();
      }
      if (com_initialized) {
        CoUninitialize();
      }
      return 4;
    }
    main_window_ = main;

    tray_.install(main->hwnd, instance_, IDI_APP_ICON, tray_tooltip(), kMsgTrayIcon);
    if (options_.kiosk) {
      enter_kiosk(main);
    }

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }

    // Defensive sweep: every window should already be gone after WM_DESTROY.
    std::vector<HWND> leftovers;
    for (auto& window : windows_) {
      if (window->hwnd != nullptr && IsWindow(window->hwnd)) {
        leftovers.push_back(window->hwnd);
      }
    }
    for (HWND hwnd : leftovers) {
      DestroyWindow(hwnd);
    }
    windows_.clear();
    main_window_ = nullptr;
    tray_.remove();
    if (runtime_ != nullptr) {
      runtime_->stop();
    }
    if (com_initialized) {
      CoUninitialize();
    }
    return exit_code_;
  }

  void remove_window(AppWindow* window) {
    for (auto it = windows_.begin(); it != windows_.end(); ++it) {
      if (it->get() == window) {
        if (main_window_ == window) {
          main_window_ = nullptr;
        }
        windows_.erase(it);
        return;
      }
    }
  }

 private:
  bool prepare_backend(int& exit_code) {
    exit_code_ = 0;
    exe_dir_ = executable_directory();
    base_dir_ = per_user_base_directory();
    settings_path_ = base_dir_ / "desktop.json";
    webview2_dir_ = base_dir_ / "webview2";
    std::error_code ec;
    std::filesystem::create_directories(webview2_dir_, ec);

    if (!options_.attach_url.empty()) {
      attach_mode_ = true;
      base_url_ = widen(options_.attach_url);
      while (!base_url_.empty() && base_url_.back() == L'/') {
        base_url_.pop_back();
      }
      origin_ = compute_origin(base_url_);
      if (base_url_.empty() || origin_.empty()) {
        show_fatal(L"The --attach URL is not valid.");
        exit_code = sentinel::app::kExitUsage;
        return false;
      }
      setup_token_ = read_attach_setup_token();
      return true;
    }

    data_dir_ = options_.data_explicit ? options_.data_dir : base_dir_ / "data";
    config_path_ = options_.config_explicit ? options_.config_path : base_dir_ / "sentinel.json";

    if (!options_.config_explicit) {
      std::filesystem::create_directories(base_dir_, ec);
      std::error_code exists_ec;
      if (!std::filesystem::exists(config_path_, exists_ec)) {
        if (!seed_config_file()) {
          show_fatal(L"Could not create the default configuration at " + config_path_.wstring() +
                     L".\n\nThe Safe Sentinel example configuration is missing from the installation.");
          exit_code = sentinel::app::kExitConfigInvalid;
          return false;
        }
      }
    }

    const std::filesystem::path web_root = find_web_root();
    if (web_root.empty()) {
      show_fatal(L"The Safe Sentinel web interface files (web/index.html) were not found next to "
                 L"the application. Reinstall Safe Sentinel.");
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
      show_fatal(L"Safe Sentinel could not start:\n\n" + truncate_for_display(widen(error), 3000));
      exit_code = start_code == 0 ? sentinel::app::kExitStartupFailed : start_code;
      runtime_.reset();
      return false;
    }
    const int port = runtime_->http_port();
    if (port <= 0) {
      show_fatal(L"Safe Sentinel started but the local web server is not listening.");
      runtime_->stop();
      runtime_.reset();
      exit_code = sentinel::app::kExitStartupFailed;
      return false;
    }
    base_url_ = L"http://127.0.0.1:" + std::to_wstring(port);
    origin_ = base_url_;
    setup_token_ = widen(runtime_->setup_token());
    return true;
  }

  std::filesystem::path find_web_root() const {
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

  std::filesystem::path resolve_support_file(const std::filesystem::path& relative) const {
    std::vector<std::filesystem::path> candidates;
    candidates.push_back(data_dir_ / relative);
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

  bool seed_config_file() const {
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
      // Keep the original example text; runtime validation reports the problem.
    }
    std::error_code dir_ec;
    std::filesystem::create_directories(config_path_.parent_path(), dir_ec);
    std::ofstream output(config_path_, std::ios::binary | std::ios::trunc);
    if (!output) {
      return false;
    }
    output << text;
    return output.good();
  }

  std::wstring read_attach_setup_token() const {
    wchar_t buffer[512];
    const DWORD length = GetEnvironmentVariableW(
        L"SAFE_SENTINEL_SETUP_TOKEN", buffer,
        static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0])));
    if (length > 0 && length < sizeof(buffer) / sizeof(buffer[0])) {
      return std::wstring(buffer, length);
    }
    wchar_t program_data[MAX_PATH];
    const DWORD program_data_length =
        GetEnvironmentVariableW(L"ProgramData", program_data,
                                static_cast<DWORD>(sizeof(program_data) / sizeof(program_data[0])));
    if (program_data_length == 0 ||
        program_data_length >= sizeof(program_data) / sizeof(program_data[0])) {
      return {};
    }
    const std::filesystem::path token_file =
        std::filesystem::path(std::wstring(program_data, program_data_length)) / "SafeSentinel" /
        "setup-token.txt";
    const std::string text = read_text_file(token_file);
    if (text.empty() || text.size() > 512U) {
      return {};
    }
    return trim_ascii(text);
  }

  bool register_window_class() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &DesktopShell::window_proc;
    wc.hInstance = instance_;
    icon_big_ = static_cast<HICON>(LoadImageW(
        instance_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
        GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    icon_small_ = static_cast<HICON>(LoadImageW(
        instance_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    wc.hIcon = icon_big_ != nullptr ? icon_big_ : LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = icon_small_ != nullptr ? icon_small_ : wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    background_brush_ = CreateSolidBrush(RGB(10, 10, 12));
    wc.hbrBackground = background_brush_;
    wc.lpszClassName = kWindowClassName;
    window_class_ = RegisterClassExW(&wc);
    return window_class_ != 0;
  }

  AppWindow* main_window() const { return main_window_; }

  AppWindow* find_window(HWND hwnd) const {
    if (hwnd == nullptr) {
      return nullptr;
    }
    for (const auto& window : windows_) {
      if (window->hwnd == hwnd) {
        return window.get();
      }
    }
    return nullptr;
  }

  RECT default_window_rect() const {
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const UINT dpi = GetDpiForSystem();
    const int work_width = work.right - work.left;
    const int work_height = work.bottom - work.top;
    const int width = std::min(scale_for_dpi(1240, dpi), work_width);
    const int height = std::min(scale_for_dpi(800, dpi), work_height);
    RECT rect{};
    rect.left = work.left + (work_width - width) / 2;
    rect.top = work.top + (work_height - height) / 2;
    rect.right = rect.left + width;
    rect.bottom = rect.top + height;
    return rect;
  }

  bool load_window_settings(int& x, int& y, int& w, int& h, bool& maximized) const {
    const std::string text = read_text_file(settings_path_);
    if (text.empty()) {
      return false;
    }
    try {
      const json root = json::parse(text);
      if (!root.contains("window") || !root.at("window").is_object()) {
        return false;
      }
      const json& wnd = root.at("window");
      if (!wnd.contains("x") || !wnd.contains("y") || !wnd.contains("width") ||
          !wnd.contains("height")) {
        return false;
      }
      const int sx = wnd.at("x").get<int>();
      const int sy = wnd.at("y").get<int>();
      const int sw = wnd.at("width").get<int>();
      const int sh = wnd.at("height").get<int>();
      if (sw < 800 || sh < 600 || sw > 20000 || sh > 20000) {
        return false;
      }
      RECT candidate{sx, sy, sx + sw, sy + sh};
      if (MonitorFromRect(&candidate, MONITOR_DEFAULTTONULL) == nullptr) {
        return false;
      }
      const HMONITOR monitor = MonitorFromRect(&candidate, MONITOR_DEFAULTTONEAREST);
      MONITORINFO info{};
      info.cbSize = sizeof(info);
      if (monitor != nullptr && GetMonitorInfoW(monitor, &info)) {
        RECT intersection{};
        if (!IntersectRect(&intersection, &candidate, &info.rcWork)) {
          return false;
        }
        if ((intersection.right - intersection.left) < 120 ||
            (intersection.bottom - intersection.top) < 80) {
          return false;
        }
      }
      x = sx;
      y = sy;
      w = sw;
      h = sh;
      maximized = wnd.value("maximized", false);
      return true;
    } catch (const std::exception&) {
      return false;
    }
  }

  void save_window_settings() const {
    AppWindow* main = main_window();
    if (main == nullptr || main->hwnd == nullptr || !IsWindow(main->hwnd)) {
      return;
    }
    RECT normal{};
    bool maximized = false;
    if (main->kiosk && main->kiosk_saved_placement.length == sizeof(WINDOWPLACEMENT)) {
      normal = main->kiosk_saved_placement.rcNormalPosition;
      maximized = main->kiosk_saved_placement.showCmd == SW_SHOWMAXIMIZED;
    } else if (IsIconic(main->hwnd) || IsZoomed(main->hwnd)) {
      WINDOWPLACEMENT placement{};
      placement.length = sizeof(placement);
      if (!GetWindowPlacement(main->hwnd, &placement)) {
        return;
      }
      normal = placement.rcNormalPosition;
      maximized = IsZoomed(main->hwnd) != FALSE;
    } else if (!GetWindowRect(main->hwnd, &normal)) {
      return;
    }
    const int width = normal.right - normal.left;
    const int height = normal.bottom - normal.top;
    if (width < 400 || height < 300) {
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
    root["window"] = {{"x", normal.left},
                      {"y", normal.top},
                      {"width", width},
                      {"height", height},
                      {"maximized", maximized}};
    std::error_code ec;
    std::filesystem::create_directories(settings_path_.parent_path(), ec);
    std::ofstream output(settings_path_, std::ios::binary | std::ios::trunc);
    if (output) {
      output << root.dump(2) << "\n";
    }
  }

  void start_webview(AppWindow* window) {
    const HWND hwnd = window->hwnd;
    WebViewCallbacks callbacks;
    callbacks.navigation_completed = [this, hwnd](bool success, int status) {
      on_navigation_completed(hwnd, success, status);
    };
    callbacks.title_changed = [this, hwnd](const std::wstring& title) {
      if (AppWindow* target = find_window(hwnd); target != nullptr && !title.empty()) {
        SetWindowTextW(target->hwnd, title.c_str());
      }
    };
    callbacks.new_window_requested = [this](const std::wstring& uri, bool user_initiated) {
      handle_new_window(uri, user_initiated);
    };
    callbacks.web_message_received = [this, hwnd](const std::string& message) {
      handle_web_message(hwnd, message);
    };
    callbacks.process_failed = [hwnd](int kind) {
      PostMessageW(hwnd, kMsgProcessFailed, static_cast<WPARAM>(kind), 0);
    };
    callbacks.window_close_requested = [this, hwnd]() {
      if (AppWindow* target = find_window(hwnd)) {
        if (target->is_main) {
          hide_to_tray();
        } else {
          DestroyWindow(target->hwnd);
        }
      }
    };
    callbacks.accelerator_key_pressed = [this, hwnd](UINT key, bool key_down) {
      return on_accelerator_key(hwnd, key, key_down);
    };

    window->webview.create(
        hwnd, webview2_dir_.wstring(), devtools_enabled(), std::move(callbacks),
        [this, hwnd](bool ok, const std::wstring& error) { on_webview_ready(hwnd, ok, error); });

    RECT client{};
    if (GetClientRect(hwnd, &client)) {
      window->webview.set_bounds(client);
    }
  }

  AppWindow* open_app_window(const std::wstring& url, bool is_main, bool show) {
    auto window = std::make_unique<AppWindow>();
    AppWindow* raw = window.get();
    raw->shell = this;
    raw->is_main = is_main;
    raw->initial_url = url;
    raw->started_as_guard = is_guard_url(url);
    raw->kiosk_saved_placement.length = sizeof(WINDOWPLACEMENT);

    RECT rect = default_window_rect();
    bool maximized = is_main;
    if (is_main) {
      int x = rect.left;
      int y = rect.top;
      int w = rect.right - rect.left;
      int h = rect.bottom - rect.top;
      if (load_window_settings(x, y, w, h, maximized)) {
        rect = RECT{x, y, x + w, y + h};
      }
    } else {
      const AppWindow* anchor = main_window_ != nullptr ? main_window_ : nullptr;
      if (anchor == nullptr && !windows_.empty()) {
        anchor = windows_.back().get();
      }
      if (anchor != nullptr && anchor->hwnd != nullptr && IsWindow(anchor->hwnd)) {
        RECT anchor_rect{};
        if (GetWindowRect(anchor->hwnd, &anchor_rect)) {
          rect.left = anchor_rect.left + 32;
          rect.top = anchor_rect.top + 32;
          rect.right = rect.left + (anchor_rect.right - anchor_rect.left);
          rect.bottom = rect.top + (anchor_rect.bottom - anchor_rect.top);
        }
      }
    }

    // Frameless top-level window: the in-app title bar (web/desktop-chrome.css)
    // replaces the native caption, while WS_THICKFRAME keeps native resize
    // borders, snapping and DWM shadow.
    const DWORD window_style = (WS_OVERLAPPEDWINDOW & ~WS_CAPTION) | WS_CLIPCHILDREN;
    const HWND hwnd = CreateWindowExW(
        WS_EX_APPWINDOW, kWindowClassName, kAppTitle, window_style, rect.left, rect.top,
        rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, instance_, raw);
    if (hwnd == nullptr) {
      return nullptr;
    }
    windows_.push_back(std::move(window));
    apply_dark_title_bar(hwnd);
    start_webview(raw);
    if (is_main && maximized) {
      ShowWindow(hwnd, SW_SHOWMAXIMIZED);
    } else {
      ShowWindow(hwnd, show ? SW_SHOW : SW_HIDE);
    }
    return raw;
  }

  void on_webview_ready(HWND hwnd, bool ok, const std::wstring& error) {
    AppWindow* window = find_window(hwnd);
    if (window == nullptr) {
      return;
    }
    if (!ok) {
      pending_error_ = error;
      PostMessageW(hwnd, kMsgWebviewFailed, 0, 0);
      return;
    }
    window->webview.navigate(window->initial_url);
    // The window may have been resized (e.g. shown maximized) while WebView2
    // was still initializing, so always re-apply the current client bounds.
    RECT client{};
    if (GetClientRect(hwnd, &client)) {
      window->webview.set_bounds(client);
      window->webview.notify_parent_window_position_changed();
    }
    if (window->is_main) {
      show_setup_token_dialog_once(hwnd);
    }
  }

  void on_webview_failed_deferred(AppWindow* window) {
    if (window->closing) {
      return;
    }
    if (window->is_main) {
      show_fatal(pending_error_);
      quit();
    } else {
      DestroyWindow(window->hwnd);
    }
  }

  void on_navigation_completed(HWND hwnd, bool success, int status) {
    AppWindow* window = find_window(hwnd);
    if (window == nullptr) {
      return;
    }
    if (!success) {
      if (status != static_cast<int>(COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED) &&
          !window->failure_dialog_shown && !window->closing) {
        window->failure_dialog_shown = true;
        const std::wstring detail = attach_mode_
                                        ? L"Check that the Safe Sentinel service is running and "
                                          L"reachable, then try again."
                                        : L"The embedded engine did not respond. Try restarting "
                                          L"Safe Sentinel.";
        MessageBoxW(hwnd,
                    (L"The Safe Sentinel page could not be loaded (error " +
                     format_hresult(static_cast<HRESULT>(status)) + L").\n\n" + detail)
                        .c_str(),
                    kAppTitle, MB_OK | MB_ICONWARNING);
      }
      return;
    }
    if (window->is_main) {
      inject_setup_token(window);
    }
    send_window_state(window);
  }

  void send_window_state(AppWindow* window) const {
    if (window == nullptr || window->closing || !window->webview.ready()) {
      return;
    }
    const bool maximized = IsZoomed(window->hwnd) != FALSE;
    window->webview.post_web_message(
        json{{"type", "window-state"}, {"maximized", maximized}}.dump());
  }

  void show_setup_token_dialog_once(HWND owner) {
    if (setup_token_.empty() || setup_dialog_shown_) {
      return;
    }
    setup_dialog_shown_ = true;
    const std::wstring text =
        L"Welcome to Safe Sentinel.\n\nFirst-run setup token:\n\n    " + setup_token_ +
        L"\n\nUse this token to create the administrator account. It is filled in automatically on "
        L"the setup page.";
    MessageBoxW(owner, text.c_str(), L"Safe Sentinel - First-run setup",
                MB_OK | MB_ICONINFORMATION);
  }

  void inject_setup_token(AppWindow* window) const {
    if (setup_token_.empty() || window == nullptr || !window->webview.ready()) {
      return;
    }
    const std::string token_json = json(narrow(setup_token_)).dump();
    const std::string script =
        "(function(){try{var el=document.getElementById('setup-token');if(el&&!el.value){"
        "el.value=" +
        token_json +
        ";el.dispatchEvent(new Event('input',{bubbles:true}));}}catch(e){}})();";
    window->webview.execute_script(widen(script));
  }

  void on_process_failed_deferred(AppWindow* window, int kind) {
    if (window->closing) {
      return;
    }
    if (kind == static_cast<int>(COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED)) {
      window->webview.close();
      start_webview(window);
    } else {
      window->webview.reload();
    }
  }

  bool on_accelerator_key(HWND hwnd, UINT key, bool key_down) {
    AppWindow* window = find_window(hwnd);
    if (window == nullptr || !key_down) {
      return false;
    }
    if (key == VK_F11) {
      PostMessageW(hwnd, kMsgToggleKiosk, 0, 0);
      return true;
    }
    if (key == VK_ESCAPE && window->kiosk) {
      PostMessageW(hwnd, kMsgExitKiosk, 0, 0);
      return true;
    }
    return false;
  }

  bool is_same_origin(const std::wstring& uri) const {
    if (origin_.empty() || uri.size() < origin_.size()) {
      return false;
    }
    for (std::size_t i = 0; i < origin_.size(); ++i) {
      if (std::towlower(static_cast<wint_t>(uri[i])) !=
          std::towlower(static_cast<wint_t>(origin_[i]))) {
        return false;
      }
    }
    if (uri.size() == origin_.size()) {
      return true;
    }
    const wchar_t next = uri[origin_.size()];
    return next == L'/' || next == L'?' || next == L'#';
  }

  bool is_guard_url(const std::wstring& url) const {
    if (!is_same_origin(url)) {
      return false;
    }
    const std::wstring remainder = url.substr(origin_.size());
    return remainder.rfind(L"/guard", 0) == 0;
  }

  void handle_new_window(const std::wstring& uri, bool user_initiated) {
    (void)user_initiated;
    if (is_same_origin(uri)) {
      open_app_window(uri, /*is_main=*/false, /*show=*/true);
      return;
    }
    if (uri.rfind(L"http://", 0) == 0 || uri.rfind(L"https://", 0) == 0 ||
        uri.rfind(L"mailto:", 0) == 0) {
      ShellExecuteW(nullptr, L"open", uri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
  }

  void handle_web_message(HWND hwnd, const std::string& text) {
    try {
      const json message = json::parse(text);
      if (!message.is_object()) {
        return;
      }
      const std::string type = message.value("type", std::string{});
      if (type == "notify") {
        notify_alert(message.value("event_id", std::string{}),
                     message.value("title", std::string{}),
                     message.value("camera", std::string{}),
                     message.value("severity", std::string{}));
      } else if (type == "window-control") {
        const std::string action = message.value("action", std::string{});
        if (action == "minimize") {
          PostMessageW(hwnd, kMsgWindowMinimize, 0, 0);
        } else if (action == "toggle-maximize") {
          PostMessageW(hwnd, kMsgWindowToggleMaximize, 0, 0);
        } else if (action == "close") {
          PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }
      } else if (type == "window-drag") {
        PostMessageW(hwnd, kMsgWindowDrag, 0, 0);
      }
    } catch (const std::exception&) {
      // Ignore malformed bridge messages.
    }
  }

  bool any_window_foreground() const {
    const HWND foreground = GetForegroundWindow();
    if (foreground == nullptr) {
      return false;
    }
    for (const auto& window : windows_) {
      if (window->hwnd == nullptr || !IsWindowVisible(window->hwnd)) {
        continue;
      }
      if (window->hwnd == foreground || IsChild(window->hwnd, foreground)) {
        return true;
      }
    }
    return false;
  }

  void notify_alert(const std::string& event_id, const std::string& title,
                    const std::string& camera, const std::string& severity) {
    if (!tray_.installed()) {
      return;
    }
    if (any_window_foreground()) {
      return;
    }
    const ULONGLONG now = GetTickCount64();
    if (!event_id.empty() && event_id == last_notify_event_ &&
        now - last_notify_tick_ < kNotifyDedupMs) {
      return;
    }
    if (now - last_notify_tick_ < kNotifyDebounceMs) {
      return;
    }
    std::wstring level = widen(severity);
    std::wstring heading = kAppTitle;
    if (!level.empty()) {
      level[0] = static_cast<wchar_t>(std::towupper(static_cast<wint_t>(level[0])));
      heading += L" - " + level + L" alert";
    } else {
      heading += L" alert";
    }
    std::wstring body = widen(title);
    const std::wstring camera_text = widen(camera);
    if (!camera_text.empty()) {
      if (!body.empty()) {
        body += L" - ";
      }
      body += camera_text;
    }
    if (body.empty()) {
      body = L"New event needs review.";
    }
    tray_.show_balloon(truncate_for_display(heading, 60), truncate_for_display(body, 220));
    last_notify_event_ = event_id;
    last_notify_tick_ = now;
  }

  void hide_to_tray() {
    AppWindow* main = main_window();
    if (main == nullptr || main->hwnd == nullptr) {
      return;
    }
    ShowWindow(main->hwnd, SW_HIDE);
    if (!tray_hint_shown_ && tray_.installed()) {
      tray_hint_shown_ = true;
      tray_.show_balloon(
          L"Safe Sentinel is still running",
          attach_mode_ ? L"The window was hidden. Use the tray icon to reopen or quit."
                       : L"Monitoring continues in the background. Use the tray icon to reopen or "
                         L"quit.");
    }
  }

  void show_main_window() {
    AppWindow* main = main_window();
    if (main == nullptr || main->hwnd == nullptr) {
      return;
    }
    if (main->kiosk) {
      ShowWindow(main->hwnd, SW_SHOW);
    } else if (IsIconic(main->hwnd)) {
      ShowWindow(main->hwnd, SW_RESTORE);
    } else {
      ShowWindow(main->hwnd, SW_SHOW);
    }
    SetForegroundWindow(main->hwnd);
    if (main->webview.ready()) {
      main->webview.focus();
    }
  }

  void open_guard_window() {
    for (const auto& window : windows_) {
      if (window->started_as_guard && !window->closing && window->hwnd != nullptr) {
        if (IsIconic(window->hwnd)) {
          ShowWindow(window->hwnd, SW_RESTORE);
        } else {
          ShowWindow(window->hwnd, SW_SHOW);
        }
        SetForegroundWindow(window->hwnd);
        return;
      }
    }
    open_app_window(base_url_ + L"/guard", /*is_main=*/false, /*show=*/true);
  }

  std::wstring tray_tooltip() const {
    return attach_mode_ ? L"Safe Sentinel" : L"Safe Sentinel - monitoring";
  }

  void reinstall_tray() {
    AppWindow* main = main_window();
    if (main == nullptr || main->hwnd == nullptr) {
      return;
    }
    tray_.install(main->hwnd, instance_, IDI_APP_ICON, tray_tooltip(), kMsgTrayIcon);
  }

  void on_tray_event(WPARAM wparam, LPARAM lparam) {
    (void)wparam;
    const UINT event = LOWORD(lparam);
    if (event == WM_LBUTTONUP || event == WM_LBUTTONDBLCLK) {
      show_main_window();
    } else if (event == WM_RBUTTONUP || event == WM_CONTEXTMENU) {
      show_tray_menu();
    } else if (event == NIN_BALLOONUSERCLICK) {
      open_guard_window();
    }
  }

  void show_tray_menu() {
    AppWindow* main = main_window();
    if (main == nullptr || main->hwnd == nullptr) {
      return;
    }
    POINT cursor{};
    GetCursorPos(&cursor);
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
      return;
    }
    AppendMenuW(menu, MF_STRING, kMenuOpen, L"Open Safe Sentinel");
    AppendMenuW(menu, MF_STRING, kMenuGuard, L"Open Guard Mode");
    AppendMenuW(menu, MF_STRING | (main->kiosk ? MF_CHECKED : 0), kMenuKiosk,
                L"Kiosk mode (F11)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuQuit, L"Quit Safe Sentinel");
    SetMenuDefaultItem(menu, kMenuOpen, FALSE);
    SetForegroundWindow(main->hwnd);
    const UINT command = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                        cursor.x, cursor.y, 0, main->hwnd, nullptr);
    DestroyMenu(menu);
    PostMessageW(main->hwnd, WM_NULL, 0, 0);
    switch (command) {
      case kMenuOpen:
        show_main_window();
        break;
      case kMenuGuard:
        open_guard_window();
        break;
      case kMenuKiosk:
        toggle_window_kiosk(main);
        break;
      case kMenuQuit:
        quit();
        break;
      default:
        break;
    }
  }

  void toggle_window_kiosk(AppWindow* window) {
    if (window == nullptr || window->hwnd == nullptr) {
      return;
    }
    if (window->kiosk) {
      leave_kiosk(window);
    } else {
      enter_kiosk(window);
    }
  }

  void enter_kiosk(AppWindow* window) {
    if (window->kiosk) {
      return;
    }
    window->kiosk_saved_placement.length = sizeof(WINDOWPLACEMENT);
    GetWindowPlacement(window->hwnd, &window->kiosk_saved_placement);
    window->kiosk_saved_style = GetWindowLongPtrW(window->hwnd, GWL_STYLE);
    const HMONITOR monitor = MonitorFromWindow(window->hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (monitor == nullptr || !GetMonitorInfoW(monitor, &info)) {
      return;
    }
    window->kiosk = true;
    const LONG_PTR borderless =
        (window->kiosk_saved_style & ~static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW)) |
        static_cast<LONG_PTR>(WS_POPUP) | static_cast<LONG_PTR>(WS_VISIBLE);
    SetWindowLongPtrW(window->hwnd, GWL_STYLE, borderless);
    SetWindowPos(window->hwnd, HWND_TOPMOST, info.rcMonitor.left, info.rcMonitor.top,
                 info.rcMonitor.right - info.rcMonitor.left,
                 info.rcMonitor.bottom - info.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    SetForegroundWindow(window->hwnd);
    if (window->webview.ready()) {
      window->webview.focus();
    }
  }

  void leave_kiosk(AppWindow* window) {
    if (!window->kiosk) {
      return;
    }
    window->kiosk = false;
    SetWindowLongPtrW(window->hwnd, GWL_STYLE, window->kiosk_saved_style);
    SetWindowPos(window->hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    if (window->kiosk_saved_placement.length == sizeof(WINDOWPLACEMENT)) {
      SetWindowPlacement(window->hwnd, &window->kiosk_saved_placement);
    }
    ShowWindow(window->hwnd, SW_SHOW);
    SetForegroundWindow(window->hwnd);
    if (window->webview.ready()) {
      RECT client{};
      if (GetClientRect(window->hwnd, &client)) {
        window->webview.set_bounds(client);
      }
    }
  }

  void quit() {
    if (quitting_) {
      return;
    }
    quitting_ = true;
    tray_.remove();
    save_window_settings();
    std::vector<HWND> handles;
    for (const auto& window : windows_) {
      if (window->hwnd != nullptr && IsWindow(window->hwnd)) {
        handles.push_back(window->hwnd);
      }
    }
    for (HWND hwnd : handles) {
      if (IsWindow(hwnd)) {
        DestroyWindow(hwnd);
      }
    }
    if (runtime_ != nullptr) {
      runtime_->stop();
    }
  }

  bool devtools_enabled() const {
    wchar_t value[8];
    const DWORD length = GetEnvironmentVariableW(
        L"SAFE_SENTINEL_DESKTOP_DEVTOOLS", value,
        static_cast<DWORD>(sizeof(value) / sizeof(value[0])));
    if (length == 0 || length >= sizeof(value) / sizeof(value[0])) {
      return false;
    }
    return value[0] == L'1' || value[0] == L'y' || value[0] == L'Y';
  }

  void show_fatal(const std::wstring& message) const {
    MessageBoxW(nullptr, message.c_str(), kAppTitle, MB_OK | MB_ICONERROR);
  }

  static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    AppWindow* window = nullptr;
    if (message == WM_NCCREATE) {
      const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
      window = static_cast<AppWindow*>(create->lpCreateParams);
      if (window != nullptr) {
        window->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window));
      }
    } else {
      window = reinterpret_cast<AppWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (message == WM_NCDESTROY) {
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
      if (window != nullptr && window->shell != nullptr) {
        window->shell->remove_window(window);
      }
      return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    if (window != nullptr && window->shell != nullptr) {
      return window->shell->handle_window_message(window, message, wparam, lparam);
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
  }

  LRESULT handle_window_message(AppWindow* window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
      case WM_SIZE:
        if (wparam != SIZE_MINIMIZED && !window->closing && window->webview.ready()) {
          RECT client{};
          if (GetClientRect(window->hwnd, &client)) {
            window->webview.set_bounds(client);
            window->webview.notify_parent_window_position_changed();
          }
        }
        if (wparam == SIZE_MAXIMIZED || wparam == SIZE_RESTORED) {
          send_window_state(window);
        }
        return 0;
      case WM_NCCALCSIZE:
        if (wparam != FALSE) {
          auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
          if (IsZoomed(window->hwnd)) {
            // A maximized frameless window has off-screen thick-frame padding;
            // pin the client area to the monitor work area so the app fills the
            // screen edge to edge above the taskbar.
            const HMONITOR monitor = MonitorFromWindow(window->hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO monitor_info{};
            monitor_info.cbSize = sizeof(monitor_info);
            if (monitor != nullptr && GetMonitorInfoW(monitor, &monitor_info)) {
              params->rgrc[0] = monitor_info.rcWork;
              return 0;
            }
          } else {
            // Restored: keep invisible resize strips on the left, right and
            // bottom, but start the client at the very top so the in-app title
            // bar sits flush with the window edge.
            RECT proposed = params->rgrc[0];
            const UINT dpi = GetDpiForWindow(window->hwnd);
            const int frame_x = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi) +
                                GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi);
            const int frame_y = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi) +
                                GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi);
            params->rgrc[0].left = proposed.left + frame_x;
            params->rgrc[0].right = proposed.right - frame_x;
            params->rgrc[0].bottom = proposed.bottom - frame_y;
            params->rgrc[0].top = proposed.top;
            return 0;
          }
        }
        break;
      case WM_MOVE:
        if (!window->closing && window->webview.ready()) {
          window->webview.notify_parent_window_position_changed();
        }
        return 0;
      case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
        const UINT dpi = GetDpiForWindow(window->hwnd);
        info->ptMinTrackSize.x = scale_for_dpi(900, dpi);
        info->ptMinTrackSize.y = scale_for_dpi(600, dpi);
        return 0;
      }
      case WM_DPICHANGED: {
        const auto* suggested = reinterpret_cast<const RECT*>(lparam);
        SetWindowPos(window->hwnd, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
      }
      case WM_SETFOCUS:
        if (!window->closing && window->webview.ready()) {
          window->webview.focus();
        }
        return 0;
      case WM_CLOSE:
        if (window->is_main && !quitting_) {
          hide_to_tray();
          return 0;
        }
        DestroyWindow(window->hwnd);
        return 0;
      case WM_DESTROY:
        window->closing = true;
        window->webview.close();
        if (window->is_main) {
          PostQuitMessage(exit_code_);
        }
        return 0;
      case WM_QUERYENDSESSION:
        quitting_ = true;
        return TRUE;
      case WM_ENDSESSION:
        if (wparam != 0) {
          PostMessageW(window->hwnd, WM_CLOSE, 0, 0);
        }
        return 0;
      case kMsgTrayIcon:
        if (window->is_main) {
          on_tray_event(wparam, lparam);
        }
        return 0;
      case kMsgActivate:
        show_main_window();
        return 0;
      case kMsgToggleKiosk:
        toggle_window_kiosk(window);
        return 0;
      case kMsgExitKiosk:
        leave_kiosk(window);
        return 0;
      case kMsgWindowMinimize:
        ShowWindow(window->hwnd, SW_MINIMIZE);
        return 0;
      case kMsgWindowToggleMaximize:
        ShowWindow(window->hwnd, IsZoomed(window->hwnd) ? SW_RESTORE : SW_MAXIMIZE);
        return 0;
      case kMsgWindowDrag:
        ReleaseCapture();
        SendMessageW(window->hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        return 0;
      case kMsgWebviewFailed:
        on_webview_failed_deferred(window);
        return 0;
      case kMsgProcessFailed:
        on_process_failed_deferred(window, static_cast<int>(wparam));
        return 0;
      default:
        break;
    }
    if (taskbar_created_message_ != 0 && message == taskbar_created_message_) {
      if (window->is_main) {
        reinstall_tray();
      }
      return 0;
    }
    return DefWindowProcW(window->hwnd, message, wparam, lparam);
  }

  HINSTANCE instance_ = nullptr;
  sentinel::app::CliOptions options_;
  bool attach_mode_ = false;
  bool quitting_ = false;
  bool tray_hint_shown_ = false;
  bool setup_dialog_shown_ = false;
  int exit_code_ = 0;

  std::filesystem::path exe_dir_;
  std::filesystem::path base_dir_;
  std::filesystem::path data_dir_;
  std::filesystem::path config_path_;
  std::filesystem::path webview2_dir_;
  std::filesystem::path settings_path_;

  std::wstring base_url_;
  std::wstring origin_;
  std::wstring setup_token_;
  std::wstring pending_error_;
  std::string last_notify_event_;
  ULONGLONG last_notify_tick_ = 0;

  std::unique_ptr<sentinel::app::Runtime> runtime_;
  std::vector<std::unique_ptr<AppWindow>> windows_;
  AppWindow* main_window_ = nullptr;
  TrayIcon tray_;
  ATOM window_class_ = 0;
  HICON icon_big_ = nullptr;
  HICON icon_small_ = nullptr;
  HBRUSH background_brush_ = nullptr;
  HANDLE single_instance_mutex_ = nullptr;
  UINT taskbar_created_message_ = 0;
};

int run_desktop_shell(HINSTANCE instance, const sentinel::app::CliOptions& options) {
  DesktopShell shell(instance, options);
  return shell.run();
}

}  // namespace sentinel::desktop
