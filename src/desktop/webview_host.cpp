#include "desktop/webview_host.hpp"

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>

#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <utility>

#ifndef interface
#define interface struct
#endif
#ifndef MIDL_INTERFACE
#define MIDL_INTERFACE(x) struct
#endif

#include "WebView2.h"
#include "desktop/desktop_util.hpp"

namespace sentinel::desktop {
namespace {

// Minimal COM callback implementation. WebView2 only ever calls
// QueryInterface(IUnknown or the handler's own IID), AddRef, Release and
// Invoke, so no ATL/WRL runtime is required (and MinGW can compile it).
template <typename Interface, typename... Args>
class ComCallback final : public Interface {
 public:
  using Handler = std::function<HRESULT(Args...)>;

  ComCallback(const IID& iid, Handler handler) : iid_(iid), handler_(std::move(handler)) {}
  ComCallback(const ComCallback&) = delete;
  ComCallback& operator=(const ComCallback&) = delete;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (ppv == nullptr) {
      return E_POINTER;
    }
    if (riid == IID_IUnknown || IsEqualIID(riid, iid_)) {
      *ppv = static_cast<Interface*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override {
    return static_cast<ULONG>(InterlockedIncrement(&references_));
  }

  ULONG STDMETHODCALLTYPE Release() override {
    const LONG remaining = InterlockedDecrement(&references_);
    if (remaining == 0) {
      delete this;
    }
    return static_cast<ULONG>(remaining);
  }

  HRESULT STDMETHODCALLTYPE Invoke(Args... args) override { return handler_(args...); }

 private:
  IID iid_;
  Handler handler_;
  LONG references_ = 1;
};

std::wstring take_com_string(LPWSTR raw) {
  if (raw == nullptr) {
    return {};
  }
  std::wstring value(raw);
  CoTaskMemFree(raw);
  return value;
}

HRESULT copy_com_string(const std::wstring& text, LPWSTR* out) {
  if (out == nullptr) {
    return E_POINTER;
  }
  *out = nullptr;
  const std::size_t bytes = (text.size() + 1U) * sizeof(wchar_t);
  auto* buffer = static_cast<LPWSTR>(CoTaskMemAlloc(bytes));
  if (buffer == nullptr) {
    return E_OUTOFMEMORY;
  }
  std::memcpy(buffer, text.c_str(), bytes);
  *out = buffer;
  return S_OK;
}

std::wstring downloads_folder() {
  static const GUID kFolderIdDownloads = {0x374de290,
                                          0x123f,
                                          0x4565,
                                          {0x91, 0x64, 0x39, 0xc4, 0x92, 0x5e, 0x46, 0x7b}};
  PWSTR raw = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(kFolderIdDownloads, 0, nullptr, &raw)) && raw != nullptr) {
    std::wstring folder(raw);
    CoTaskMemFree(raw);
    if (!folder.empty()) {
      return folder;
    }
  }
  wchar_t profile[MAX_PATH] = {};
  const DWORD profile_len = GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
  if (profile_len > 0 && profile_len < MAX_PATH) {
    return std::wstring(profile, profile_len) + L"\\Downloads";
  }
  wchar_t temp[MAX_PATH] = {};
  const DWORD temp_len = GetTempPathW(MAX_PATH, temp);
  if (temp_len > 0 && temp_len < MAX_PATH) {
    return std::wstring(temp, temp_len);
  }
  return L".";
}

std::wstring sanitize_file_name(const std::wstring& suggested) {
  std::wstring name;
  name.reserve(suggested.size());
  for (const wchar_t ch : suggested) {
    if (ch < 0x20 || ch == L'<' || ch == L'>' || ch == L':' || ch == L'"' || ch == L'/' ||
        ch == L'\\' || ch == L'|' || ch == L'?' || ch == L'*') {
      name.push_back(L'_');
    } else {
      name.push_back(ch);
    }
  }
  while (!name.empty() && (name.back() == L'.' || name.back() == L' ')) {
    name.pop_back();
  }
  while (!name.empty() && name.front() == L' ') {
    name.erase(name.begin());
  }
  if (name.empty() || name == L"." || name == L"..") {
    return L"download.bin";
  }
  if (name.size() > 180U) {
    const auto dot = name.rfind(L'.');
    std::wstring extension;
    if (dot != std::wstring::npos && name.size() - dot <= 20U) {
      extension = name.substr(dot);
    }
    name = name.substr(0, 180U - extension.size()) + extension;
  }
  return name;
}

std::wstring unique_download_path(const std::wstring& folder, const std::wstring& file_name) {
  const std::wstring first = folder + L"\\" + file_name;
  if (GetFileAttributesW(first.c_str()) == INVALID_FILE_ATTRIBUTES) {
    return first;
  }
  const auto dot = file_name.rfind(L'.');
  const std::wstring stem = dot == std::wstring::npos ? file_name : file_name.substr(0, dot);
  const std::wstring extension = dot == std::wstring::npos ? L"" : file_name.substr(dot);
  for (int index = 1; index < 1000; ++index) {
    const std::wstring candidate =
        folder + L"\\" + stem + L" (" + std::to_wstring(index) + L")" + extension;
    if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES) {
      return candidate;
    }
  }
  return folder + L"\\" + std::to_wstring(GetTickCount64()) + L"-" + file_name;
}

// Chromium switches passed to the WebView2 environment. Background timer
// throttling would slow the Guard view's alert polling while the window is
// hidden to the tray, and the autoplay policy lets the guard chime play
// without a fresh user gesture after a navigation.
constexpr wchar_t kAdditionalBrowserArguments[] =
    L"--disable-background-timer-throttling --disable-backgrounding-occluded-windows "
    L"--disable-renderer-backgrounding --autoplay-policy=no-user-gesture-required";

// Custom environment options let us pass Chromium switches. The loader
// requires a concrete TargetCompatibleBrowserVersion (an empty string is
// rejected with E_INVALIDARG), so callers pass the installed runtime version.
class EnvironmentOptions final : public ICoreWebView2EnvironmentOptions {
 public:
  EnvironmentOptions(std::wstring additional_arguments, std::wstring target_version)
      : additional_arguments_(std::move(additional_arguments)),
        target_version_(std::move(target_version)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (ppv == nullptr) {
      return E_POINTER;
    }
    if (riid == IID_IUnknown || IsEqualIID(riid, IID_ICoreWebView2EnvironmentOptions)) {
      *ppv = static_cast<ICoreWebView2EnvironmentOptions*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override {
    return static_cast<ULONG>(InterlockedIncrement(&references_));
  }

  ULONG STDMETHODCALLTYPE Release() override {
    const LONG remaining = InterlockedDecrement(&references_);
    if (remaining == 0) {
      delete this;
    }
    return static_cast<ULONG>(remaining);
  }

  HRESULT STDMETHODCALLTYPE get_AdditionalBrowserArguments(LPWSTR* value) override {
    return copy_com_string(additional_arguments_, value);
  }

  HRESULT STDMETHODCALLTYPE put_AdditionalBrowserArguments(LPCWSTR value) override {
    additional_arguments_ = value != nullptr ? value : L"";
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE get_Language(LPWSTR* value) override {
    if (value == nullptr) {
      return E_POINTER;
    }
    *value = nullptr;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE put_Language(LPCWSTR) override { return S_OK; }

  HRESULT STDMETHODCALLTYPE get_TargetCompatibleBrowserVersion(LPWSTR* value) override {
    return copy_com_string(target_version_, value);
  }

  HRESULT STDMETHODCALLTYPE put_TargetCompatibleBrowserVersion(LPCWSTR) override { return S_OK; }

  HRESULT STDMETHODCALLTYPE get_AllowSingleSignOnUsingOSPrimaryAccount(BOOL* allow) override {
    if (allow == nullptr) {
      return E_POINTER;
    }
    *allow = FALSE;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE put_AllowSingleSignOnUsingOSPrimaryAccount(BOOL) override {
    return S_OK;
  }

 private:
  std::wstring additional_arguments_;
  std::wstring target_version_;
  LONG references_ = 1;
};

using CreateEnvironmentFn = HRESULT(__stdcall*)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
                                                ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
using GetVersionFn = HRESULT(__stdcall*)(PCWSTR, LPWSTR*);

std::wstring installed_runtime_version(HMODULE loader) {
  FARPROC symbol = GetProcAddress(loader, "GetAvailableCoreWebView2BrowserVersionString");
  if (symbol == nullptr) {
    return {};
  }
  GetVersionFn version_fn = nullptr;
  static_assert(sizeof(version_fn) == sizeof(symbol), "unexpected function pointer size");
  std::memcpy(&version_fn, &symbol, sizeof(version_fn));
  LPWSTR raw_version = nullptr;
  if (FAILED(version_fn(nullptr, &raw_version)) || raw_version == nullptr) {
    return {};
  }
  std::wstring version(raw_version);
  CoTaskMemFree(raw_version);
  return version;
}

struct SharedState {
  WebViewCallbacks callbacks;
  WebViewHost::ReadyCallback on_ready;
  std::wstring pending_url;
  bool closing = false;
  bool ready = false;
};

}  // namespace

struct WebViewHost::Impl {
  HWND parent = nullptr;
  std::wstring user_data_folder;
  bool enable_devtools = false;
  std::shared_ptr<SharedState> shared = std::make_shared<SharedState>();
  ICoreWebView2Environment* environment = nullptr;
  ICoreWebView2Controller* controller = nullptr;
  ICoreWebView2* webview = nullptr;
  HMODULE loader = nullptr;
  int loader_call_depth = 0;
  bool loader_pending_free = false;
  RECT bounds{0, 0, 0, 0};
  bool visible = true;

  ~Impl() { close(); }

  void free_loader() {
    if (loader != nullptr) {
      FreeLibrary(loader);
      loader = nullptr;
    }
    loader_pending_free = false;
  }

  void close() {
    if (shared != nullptr) {
      shared->closing = true;
      shared->on_ready = nullptr;
    }
    if (webview != nullptr) {
      webview->Release();
      webview = nullptr;
    }
    if (controller != nullptr) {
      controller->Close();
      controller->Release();
      controller = nullptr;
    }
    if (environment != nullptr) {
      environment->Release();
      environment = nullptr;
    }
    if (loader != nullptr) {
      if (loader_call_depth > 0) {
        loader_pending_free = true;
      } else {
        free_loader();
      }
    }
    shared->ready = false;
  }

  void fail(const std::wstring& message) {
    if (shared->closing) {
      return;
    }
    shared->ready = false;
    if (shared->on_ready) {
      auto callback = std::move(shared->on_ready);
      shared->on_ready = nullptr;
      callback(false, message);
    }
  }

  void finish_ready() {
    shared->ready = true;
    if (!shared->pending_url.empty()) {
      const std::wstring url = std::move(shared->pending_url);
      shared->pending_url.clear();
      webview->Navigate(url.c_str());
    }
    if (shared->on_ready) {
      auto callback = std::move(shared->on_ready);
      shared->on_ready = nullptr;
      callback(true, {});
    }
  }

  void subscribe_events() {
    const std::shared_ptr<SharedState> state = shared;

    {
      auto* handler = new ComCallback<ICoreWebView2NavigationCompletedEventHandler, ICoreWebView2*,
                                      ICoreWebView2NavigationCompletedEventArgs*>(
          IID_ICoreWebView2NavigationCompletedEventHandler,
          [state](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
            if (state->closing) {
              return S_OK;
            }
            BOOL success = FALSE;
            COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
            if (args != nullptr) {
              args->get_IsSuccess(&success);
              args->get_WebErrorStatus(&status);
            }
            if (state->callbacks.navigation_completed) {
              state->callbacks.navigation_completed(success != FALSE, static_cast<int>(status));
            }
            return S_OK;
          });
      EventRegistrationToken token{};
      webview->add_NavigationCompleted(handler, &token);
      handler->Release();
    }
    {
      auto* handler =
          new ComCallback<ICoreWebView2DocumentTitleChangedEventHandler, ICoreWebView2*, IUnknown*>(
              IID_ICoreWebView2DocumentTitleChangedEventHandler,
              [state](ICoreWebView2* sender, IUnknown*) -> HRESULT {
                if (state->closing || sender == nullptr) {
                  return S_OK;
                }
                LPWSTR raw = nullptr;
                std::wstring title;
                if (SUCCEEDED(sender->get_DocumentTitle(&raw))) {
                  title = take_com_string(raw);
                }
                if (!title.empty() && state->callbacks.title_changed) {
                  state->callbacks.title_changed(title);
                }
                return S_OK;
              });
      EventRegistrationToken token{};
      webview->add_DocumentTitleChanged(handler, &token);
      handler->Release();
    }
    {
      auto* handler = new ComCallback<ICoreWebView2NewWindowRequestedEventHandler, ICoreWebView2*,
                                      ICoreWebView2NewWindowRequestedEventArgs*>(
          IID_ICoreWebView2NewWindowRequestedEventHandler,
          [state](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
            if (state->closing || args == nullptr) {
              return S_OK;
            }
            LPWSTR raw = nullptr;
            std::wstring uri;
            if (SUCCEEDED(args->get_Uri(&raw))) {
              uri = take_com_string(raw);
            }
            BOOL user_initiated = FALSE;
            args->get_IsUserInitiated(&user_initiated);
            args->put_Handled(TRUE);
            if (!uri.empty() && state->callbacks.new_window_requested) {
              state->callbacks.new_window_requested(uri, user_initiated != FALSE);
            }
            return S_OK;
          });
      EventRegistrationToken token{};
      webview->add_NewWindowRequested(handler, &token);
      handler->Release();
    }
    {
      auto* handler = new ComCallback<ICoreWebView2WebMessageReceivedEventHandler, ICoreWebView2*,
                                      ICoreWebView2WebMessageReceivedEventArgs*>(
          IID_ICoreWebView2WebMessageReceivedEventHandler,
          [state](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
            if (state->closing || args == nullptr) {
              return S_OK;
            }
            LPWSTR raw = nullptr;
            std::string message;
            if (SUCCEEDED(args->get_WebMessageAsJson(&raw))) {
              message = narrow(take_com_string(raw));
            }
            if (!message.empty() && state->callbacks.web_message_received) {
              state->callbacks.web_message_received(message);
            }
            return S_OK;
          });
      EventRegistrationToken token{};
      webview->add_WebMessageReceived(handler, &token);
      handler->Release();
    }
    {
      auto* handler =
          new ComCallback<ICoreWebView2ProcessFailedEventHandler, ICoreWebView2*,
                          ICoreWebView2ProcessFailedEventArgs*>(
              IID_ICoreWebView2ProcessFailedEventHandler,
              [state](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                if (state->closing) {
                  return S_OK;
                }
                int kind = 0;
                if (args != nullptr) {
                  COREWEBVIEW2_PROCESS_FAILED_KIND value =
                      COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
                  args->get_ProcessFailedKind(&value);
                  kind = static_cast<int>(value);
                }
                if (state->callbacks.process_failed) {
                  state->callbacks.process_failed(kind);
                }
                return S_OK;
              });
      EventRegistrationToken token{};
      webview->add_ProcessFailed(handler, &token);
      handler->Release();
    }
    {
      auto* handler =
          new ComCallback<ICoreWebView2PermissionRequestedEventHandler, ICoreWebView2*,
                          ICoreWebView2PermissionRequestedEventArgs*>(
              IID_ICoreWebView2PermissionRequestedEventHandler,
              [state](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) -> HRESULT {
                if (state->closing) {
                  return S_OK;
                }
                if (args != nullptr) {
                  args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
                }
                return S_OK;
              });
      EventRegistrationToken token{};
      webview->add_PermissionRequested(handler, &token);
      handler->Release();
    }
    {
      auto* handler =
          new ComCallback<ICoreWebView2WindowCloseRequestedEventHandler, ICoreWebView2*, IUnknown*>(
              IID_ICoreWebView2WindowCloseRequestedEventHandler,
              [state](ICoreWebView2*, IUnknown*) -> HRESULT {
                if (state->closing) {
                  return S_OK;
                }
                if (state->callbacks.window_close_requested) {
                  state->callbacks.window_close_requested();
                }
                return S_OK;
              });
      EventRegistrationToken token{};
      webview->add_WindowCloseRequested(handler, &token);
      handler->Release();
    }
    {
      auto* handler = new ComCallback<ICoreWebView2AcceleratorKeyPressedEventHandler,
                                      ICoreWebView2Controller*,
                                      ICoreWebView2AcceleratorKeyPressedEventArgs*>(
          IID_ICoreWebView2AcceleratorKeyPressedEventHandler,
          [state](ICoreWebView2Controller*,
                  ICoreWebView2AcceleratorKeyPressedEventArgs* args) -> HRESULT {
            if (state->closing || args == nullptr) {
              return S_OK;
            }
            COREWEBVIEW2_KEY_EVENT_KIND kind = COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN;
            UINT key = 0;
            args->get_KeyEventKind(&kind);
            args->get_VirtualKey(&key);
            const bool key_down = kind == COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN ||
                                  kind == COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN;
            if (state->callbacks.accelerator_key_pressed &&
                state->callbacks.accelerator_key_pressed(key, key_down)) {
              args->put_Handled(TRUE);
            }
            return S_OK;
          });
      EventRegistrationToken token{};
      controller->add_AcceleratorKeyPressed(handler, &token);
      handler->Release();
    }

    // Evidence exports (snapshots, clips, reports) are saved straight into
    // the user's Downloads folder with a collision-free name so the WebView2
    // download flyout never covers the kiosk view.
    ICoreWebView2_4* webview4 = nullptr;
    if (SUCCEEDED(webview->QueryInterface(IID_ICoreWebView2_4,
                                          reinterpret_cast<void**>(&webview4))) &&
        webview4 != nullptr) {
      auto* handler = new ComCallback<ICoreWebView2DownloadStartingEventHandler, ICoreWebView2*,
                                      ICoreWebView2DownloadStartingEventArgs*>(
          IID_ICoreWebView2DownloadStartingEventHandler,
          [](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) -> HRESULT {
            if (args == nullptr) {
              return S_OK;
            }
            std::wstring file_name = L"download.bin";
            LPWSTR suggested = nullptr;
            if (SUCCEEDED(args->get_ResultFilePath(&suggested)) && suggested != nullptr) {
              const std::wstring raw(suggested);
              CoTaskMemFree(suggested);
              const auto slash = raw.find_last_of(L"\\/");
              const std::wstring leaf = slash == std::wstring::npos ? raw : raw.substr(slash + 1);
              file_name = sanitize_file_name(leaf);
            }
            const std::wstring target = unique_download_path(downloads_folder(), file_name);
            args->put_ResultFilePath(target.c_str());
            args->put_Handled(TRUE);
            return S_OK;
          });
      EventRegistrationToken token{};
      webview4->add_DownloadStarting(handler, &token);
      handler->Release();
      webview4->Release();
    }
  }

  void configure_view() {
    ICoreWebView2Settings* settings = nullptr;
    if (SUCCEEDED(webview->get_Settings(&settings)) && settings != nullptr) {
      settings->put_IsScriptEnabled(TRUE);
      settings->put_IsWebMessageEnabled(TRUE);
      settings->put_IsStatusBarEnabled(FALSE);
      settings->put_AreDevToolsEnabled(enable_devtools ? TRUE : FALSE);
      settings->put_IsZoomControlEnabled(FALSE);
      settings->Release();
    }
    ICoreWebView2Controller2* controller2 = nullptr;
    if (SUCCEEDED(controller->QueryInterface(
            IID_ICoreWebView2Controller2, reinterpret_cast<void**>(&controller2))) &&
        controller2 != nullptr) {
      const COREWEBVIEW2_COLOR background{255, 15, 20, 25};  // web --bg #0f1419
      controller2->put_DefaultBackgroundColor(background);
      controller2->Release();
    }
    controller->put_IsVisible(visible ? TRUE : FALSE);
    controller->put_Bounds(bounds);
    subscribe_events();
  }

  HRESULT create_controller(std::weak_ptr<Impl> weak) {
    auto* handler = new ComCallback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
                                    HRESULT, ICoreWebView2Controller*>(
        IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
        [weak](HRESULT result, ICoreWebView2Controller* created) -> HRESULT {
          auto self = weak.lock();
          if (!self || self->shared->closing) {
            return S_OK;
          }
          if (FAILED(result) || created == nullptr) {
            self->fail(L"Could not create the WebView2 view (" + format_hresult(result) + L").");
            return S_OK;
          }
          self->controller = created;
          self->controller->AddRef();
          const HRESULT webview_result = self->controller->get_CoreWebView2(&self->webview);
          if (FAILED(webview_result) || self->webview == nullptr) {
            self->fail(L"Could not access the WebView2 view (" + format_hresult(webview_result) +
                       L").");
            return S_OK;
          }
          self->configure_view();
          self->finish_ready();
          return S_OK;
        });
    const HRESULT result = environment->CreateCoreWebView2Controller(parent, handler);
    handler->Release();
    return result;
  }
};

WebViewHost::WebViewHost() : impl_(std::make_shared<Impl>()) {}

WebViewHost::~WebViewHost() {
  if (impl_ != nullptr) {
    impl_->close();
  }
}

void WebViewHost::create(HWND parent, const std::wstring& user_data_folder, bool enable_devtools,
                         WebViewCallbacks callbacks, ReadyCallback on_ready) {
  const std::shared_ptr<Impl> s = impl_;
  if (s->webview != nullptr || s->shared->closing) {
    return;
  }
  s->parent = parent;
  s->user_data_folder = user_data_folder;
  s->enable_devtools = enable_devtools;
  s->shared->callbacks = std::move(callbacks);
  s->shared->on_ready = std::move(on_ready);

  if (s->loader == nullptr) {
    s->loader = LoadLibraryW(L"WebView2Loader.dll");
    if (s->loader == nullptr) {
      s->fail(L"WebView2Loader.dll could not be loaded, so the Safe Sentinel window cannot start. "
              L"The installation is incomplete; reinstall Safe Sentinel.");
      return;
    }
  }
  FARPROC symbol = GetProcAddress(s->loader, "CreateCoreWebView2EnvironmentWithOptions");
  if (symbol == nullptr) {
    s->fail(L"WebView2Loader.dll is missing the environment factory. Reinstall Safe Sentinel.");
    return;
  }
  CreateEnvironmentFn factory = nullptr;
  static_assert(sizeof(factory) == sizeof(symbol), "unexpected function pointer size");
  std::memcpy(&factory, &symbol, sizeof(factory));

  const std::weak_ptr<Impl> weak = s;
  auto* handler = new ComCallback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
                                  HRESULT, ICoreWebView2Environment*>(
      IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
      [weak](HRESULT result, ICoreWebView2Environment* environment) -> HRESULT {
        const std::shared_ptr<Impl> self = weak.lock();
        if (!self || self->shared->closing) {
          return S_OK;
        }
        if (FAILED(result) || environment == nullptr) {
          self->fail(L"The Microsoft Edge WebView2 Runtime could not be started (" +
                     format_hresult(result) +
                     L"). Install the WebView2 Runtime and start Safe Sentinel again.");
          return S_OK;
        }
        self->environment = environment;
        self->environment->AddRef();
        const HRESULT controller_result = self->create_controller(weak);
        if (FAILED(controller_result)) {
          self->fail(L"Could not create the WebView2 view (" + format_hresult(controller_result) +
                     L").");
        }
        return S_OK;
      });
  const std::wstring runtime_version = installed_runtime_version(s->loader);
  EnvironmentOptions* environment_options = nullptr;
  if (!runtime_version.empty()) {
    environment_options = new EnvironmentOptions(kAdditionalBrowserArguments, runtime_version);
  }
  ++s->loader_call_depth;
  const HRESULT result =
      factory(nullptr, s->user_data_folder.c_str(), environment_options, handler);
  if (environment_options != nullptr) {
    environment_options->Release();
  }
  handler->Release();
  --s->loader_call_depth;
  if (s->loader_call_depth == 0 && s->loader_pending_free) {
    s->free_loader();
  }
  if (FAILED(result)) {
    s->fail(L"The Microsoft Edge WebView2 Runtime could not be started (" + format_hresult(result) +
            L"). Install the WebView2 Runtime and start Safe Sentinel again.");
  }
}

void WebViewHost::close() { impl_->close(); }

bool WebViewHost::ready() const {
  return impl_->webview != nullptr && impl_->shared->ready && !impl_->shared->closing;
}

HWND WebViewHost::parent_window() const { return impl_->parent; }

void WebViewHost::navigate(const std::wstring& url) {
  if (impl_->webview == nullptr) {
    impl_->shared->pending_url = url;
    return;
  }
  impl_->webview->Navigate(url.c_str());
}

void WebViewHost::post_web_message(const std::string& json) {
  if (impl_->webview == nullptr) {
    return;
  }
  const std::wstring message = widen(json);
  impl_->webview->PostWebMessageAsJson(message.c_str());
}

void WebViewHost::execute_script(const std::wstring& script,
                                 std::function<void(const std::wstring&)> done) {
  if (impl_->webview == nullptr) {
    return;
  }
  auto* handler = new ComCallback<ICoreWebView2ExecuteScriptCompletedHandler, HRESULT, LPCWSTR>(
      IID_ICoreWebView2ExecuteScriptCompletedHandler,
      [done = std::move(done)](HRESULT, LPCWSTR result) -> HRESULT {
        if (done) {
          done(result != nullptr ? std::wstring(result) : std::wstring{});
        }
        return S_OK;
      });
  impl_->webview->ExecuteScript(script.c_str(), handler);
  handler->Release();
}

void WebViewHost::set_bounds(const RECT& bounds) {
  impl_->bounds = bounds;
  if (impl_->controller != nullptr) {
    impl_->controller->put_Bounds(bounds);
  }
}

void WebViewHost::set_visible(bool visible) {
  impl_->visible = visible;
  if (impl_->controller != nullptr) {
    impl_->controller->put_IsVisible(visible ? TRUE : FALSE);
  }
}

void WebViewHost::reload() {
  if (impl_->webview != nullptr) {
    impl_->webview->Reload();
  }
}

void WebViewHost::notify_parent_window_position_changed() {
  if (impl_->controller != nullptr) {
    impl_->controller->NotifyParentWindowPositionChanged();
  }
}

void WebViewHost::focus() {
  if (impl_->controller != nullptr) {
    impl_->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
  }
}

}  // namespace sentinel::desktop
