#pragma once

#include <windows.h>
#include <shellapi.h>

#include <string>

namespace sentinel::desktop {

// Owns the notification-area icon (Shell_NotifyIconW) for the main window.
class TrayIcon {
 public:
  TrayIcon() = default;
  ~TrayIcon();

  TrayIcon(const TrayIcon&) = delete;
  TrayIcon& operator=(const TrayIcon&) = delete;

  // Installs (or reinstalls after an Explorer restart) the icon. Tray events
  // are delivered to `owner` as `callback_message`.
  bool install(HWND owner, HINSTANCE instance, UINT icon_id, const std::wstring& tooltip,
               UINT callback_message);
  void remove();
  [[nodiscard]] bool installed() const { return installed_; }

  void set_tooltip(const std::wstring& tooltip);
  // Shows a balloon notification; returns false when the tray icon is absent.
  bool show_balloon(const std::wstring& title, const std::wstring& text, DWORD flags = NIIF_INFO);

 private:
  NOTIFYICONDATAW make_icon_data() const;

  HWND owner_ = nullptr;
  UINT callback_message_ = 0;
  UINT icon_id_ = 0;
  HICON icon_ = nullptr;
  bool owns_icon_ = false;
  std::wstring tooltip_;
  bool installed_ = false;
};

}  // namespace sentinel::desktop
