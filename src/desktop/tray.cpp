#include "desktop/tray.hpp"

#include <windows.h>
#include <shellapi.h>

namespace sentinel::desktop {

TrayIcon::~TrayIcon() { remove(); }

NOTIFYICONDATAW TrayIcon::make_icon_data() const {
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = owner_;
  data.uID = icon_id_;
  data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
  data.uCallbackMessage = callback_message_;
  data.hIcon = icon_;
  lstrcpynW(data.szTip, tooltip_.c_str(), static_cast<int>(sizeof(data.szTip) / sizeof(data.szTip[0])));
  return data;
}

bool TrayIcon::install(HWND owner, HINSTANCE instance, UINT icon_id, const std::wstring& tooltip,
                       UINT callback_message) {
  remove();
  owner_ = owner;
  icon_id_ = icon_id;
  tooltip_ = tooltip;
  callback_message_ = callback_message;

  HICON icon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(icon_id), IMAGE_ICON,
                                             GetSystemMetrics(SM_CXSMICON),
                                             GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
  owns_icon_ = icon != nullptr;
  if (icon == nullptr) {
    icon = LoadIconW(nullptr, IDI_APPLICATION);
  }
  icon_ = icon;

  NOTIFYICONDATAW data = make_icon_data();
  if (!Shell_NotifyIconW(NIM_ADD, &data)) {
    if (owns_icon_ && icon_ != nullptr) {
      DestroyIcon(icon_);
    }
    icon_ = nullptr;
    owns_icon_ = false;
    return false;
  }
  data.uVersion = NOTIFYICON_VERSION_4;
  Shell_NotifyIconW(NIM_SETVERSION, &data);
  installed_ = true;
  return true;
}

void TrayIcon::remove() {
  if (installed_) {
    NOTIFYICONDATAW data = make_icon_data();
    Shell_NotifyIconW(NIM_DELETE, &data);
    installed_ = false;
  }
  if (icon_ != nullptr) {
    if (owns_icon_) {
      DestroyIcon(icon_);
    }
    icon_ = nullptr;
    owns_icon_ = false;
  }
}

void TrayIcon::set_tooltip(const std::wstring& tooltip) {
  tooltip_ = tooltip;
  if (installed_) {
    NOTIFYICONDATAW data = make_icon_data();
    data.uFlags = NIF_TIP | NIF_SHOWTIP;
    Shell_NotifyIconW(NIM_MODIFY, &data);
  }
}

bool TrayIcon::show_balloon(const std::wstring& title, const std::wstring& text, DWORD flags) {
  if (!installed_) {
    return false;
  }
  NOTIFYICONDATAW data = make_icon_data();
  data.uFlags = NIF_INFO;
  data.dwInfoFlags = flags;
  data.uTimeout = 0;
  lstrcpynW(data.szInfoTitle, title.c_str(),
            static_cast<int>(sizeof(data.szInfoTitle) / sizeof(data.szInfoTitle[0])));
  lstrcpynW(data.szInfo, text.c_str(),
            static_cast<int>(sizeof(data.szInfo) / sizeof(data.szInfo[0])));
  return Shell_NotifyIconW(NIM_MODIFY, &data) != FALSE;
}

}  // namespace sentinel::desktop
