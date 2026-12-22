#pragma once

#include <windows.h>

#include <functional>
#include <memory>
#include <string>

namespace sentinel::desktop {

// Callbacks are always invoked on the UI thread. They are dropped once the
// host is closed or destroyed.
struct WebViewCallbacks {
  std::function<void(bool success, int web_error_status)> navigation_completed;
  std::function<void(const std::wstring& title)> title_changed;
  // `uri` is any window.open / target=_blank target. The host always marks the
  // request as handled; the shell decides whether to open an app window or the
  // system browser.
  std::function<void(const std::wstring& uri, bool user_initiated)> new_window_requested;
  // JSON text posted by the page through window.chrome.webview.postMessage().
  std::function<void(const std::string& json)> web_message_received;
  std::function<void(int process_failed_kind)> process_failed;
  std::function<void()> window_close_requested;
  // Return true to consume the key before the page sees it (kiosk shortcuts).
  std::function<bool(UINT virtual_key, bool key_down)> accelerator_key_pressed;
};

// Thin COM host around the WebView2 control (raw COM, dynamically loaded
// WebView2Loader.dll; no WRL/ATL dependency so MinGW and MSVC both build it).
class WebViewHost {
 public:
  using ReadyCallback = std::function<void(bool ok, const std::wstring& error)>;

  WebViewHost();
  ~WebViewHost();

  WebViewHost(const WebViewHost&) = delete;
  WebViewHost& operator=(const WebViewHost&) = delete;

  // Asynchronous creation. `parent` receives the WebView2 child window; the
  // host resizes it to fill the parent. `on_ready` fires on the UI thread.
  void create(HWND parent, const std::wstring& user_data_folder, bool enable_devtools,
              WebViewCallbacks callbacks, ReadyCallback on_ready);
  // Releases the controller and WebView2 objects; safe to call repeatedly.
  void close();

  [[nodiscard]] bool ready() const;
  [[nodiscard]] HWND parent_window() const;

  void navigate(const std::wstring& url);
  void post_web_message(const std::string& json);
  void execute_script(const std::wstring& script,
                      std::function<void(const std::wstring&)> done = {});
  void set_bounds(const RECT& bounds);
  void set_visible(bool visible);
  void reload();
  void notify_parent_window_position_changed();
  void focus();

 private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

}  // namespace sentinel::desktop
