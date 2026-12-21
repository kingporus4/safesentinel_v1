#include "alert/http_client.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cwchar>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <curl/curl.h>
#endif

namespace sentinel::alert {
namespace {

constexpr std::size_t kMaxResponseBodyBytes = 1024U * 1024U;

#ifdef _WIN32
// URL parsing is only needed by the WinHTTP client (libcurl parses URLs
// itself on POSIX).
struct ParsedUrl {
  bool valid = false;
  std::string scheme;
  std::string host;
  int port = 0;
  std::string path;
};

std::string lower_ascii(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  return out;
}

ParsedUrl parse_url(std::string_view url) {
  ParsedUrl out;
  const auto scheme_end = url.find("://");
  if (scheme_end == std::string_view::npos) {
    return out;
  }
  out.scheme = lower_ascii(url.substr(0, scheme_end));
  if (out.scheme != "http" && out.scheme != "https") {
    return out;
  }
  out.port = out.scheme == "https" ? 443 : 80;
  const std::string_view rest = url.substr(scheme_end + 3);
  const auto path_start = rest.find_first_of("/?");
  std::string_view authority = rest.substr(0, path_start);
  if (authority.empty()) {
    return out;
  }
  // Credentials in URLs are not supported (keep secrets out of URLs).
  if (authority.find('@') != std::string_view::npos) {
    return out;
  }
  std::string_view host;
  std::string_view port_text;
  if (authority.front() == '[') {
    const auto close = authority.find(']');
    if (close == std::string_view::npos) {
      return out;
    }
    host = authority.substr(1, close - 1);
    if (close + 1 < authority.size()) {
      if (authority[close + 1] != ':') {
        return out;
      }
      port_text = authority.substr(close + 2);
    }
  } else {
    const auto colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
      host = authority.substr(0, colon);
      port_text = authority.substr(colon + 1);
    } else {
      host = authority;
    }
  }
  if (host.empty()) {
    return out;
  }
  if (!port_text.empty()) {
    int port = 0;
    const auto parsed =
        std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
    if (parsed.ec != std::errc{} || parsed.ptr != port_text.data() + port_text.size() ||
        port <= 0 || port > 65535) {
      return out;
    }
    out.port = port;
  }
  out.host = std::string(host);
  if (path_start == std::string_view::npos) {
    out.path = "/";
  } else if (rest[path_start] == '?') {
    out.path = "/" + std::string(rest.substr(path_start));
  } else {
    out.path = std::string(rest.substr(path_start));
  }
  out.valid = true;
  return out;
}
#endif

#ifndef _WIN32

struct CurlHandleDeleter {
  void operator()(CURL* handle) const noexcept {
    if (handle != nullptr) {
      curl_easy_cleanup(handle);
    }
  }
};
struct CurlListDeleter {
  void operator()(curl_slist* list) const noexcept {
    if (list != nullptr) {
      curl_slist_free_all(list);
    }
  }
};

struct CurlWriteContext {
  HttpResponse* response = nullptr;
};

std::size_t curl_write_callback(char* data, std::size_t size, std::size_t count, void* userdata) {
  const std::size_t total = size * count;
  auto* context = static_cast<CurlWriteContext*>(userdata);
  if (context != nullptr && context->response != nullptr &&
      context->response->body.size() < kMaxResponseBodyBytes) {
    const std::size_t remaining = kMaxResponseBodyBytes - context->response->body.size();
    context->response->body.append(data, std::min(total, remaining));
  }
  return total;
}

std::size_t curl_header_callback(char* data, std::size_t size, std::size_t count, void* userdata) {
  const std::size_t total = size * count;
  auto* context = static_cast<CurlWriteContext*>(userdata);
  if (context != nullptr && context->response != nullptr) {
    std::string_view line(data, total);
    const auto colon = line.find(':');
    if (colon != std::string_view::npos) {
      const std::string name = lower_ascii(line.substr(0, colon));
      if (name == "retry-after") {
        std::string_view value = line.substr(colon + 1);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
          value.remove_prefix(1);
        }
        while (!value.empty() &&
               (value.back() == '\r' || value.back() == '\n' || value.back() == ' ')) {
          value.remove_suffix(1);
        }
        context->response->retry_after = std::string(value);
      }
    }
  }
  return total;
}

class CurlHttpClient final : public IHttpClient {
 public:
  HttpResponse send(const HttpRequest& request) override {
    HttpResponse response;
    std::unique_ptr<CURL, CurlHandleDeleter> curl(curl_easy_init());
    if (!curl) {
      response.error = "curl_easy_init failed";
      return response;
    }
    std::unique_ptr<curl_slist, CurlListDeleter> headers;
    curl_slist* raw_headers = nullptr;
    for (const auto& [name, value] : request.headers) {
      if (name.empty() || name.find_first_of("\r\n:") != std::string::npos ||
          value.find_first_of("\r\n") != std::string::npos) {
        continue;
      }
      raw_headers = curl_slist_append(raw_headers, (name + ": " + value).c_str());
    }
    headers.reset(raw_headers);

    CurlWriteContext context;
    context.response = &response;
    const int timeout = std::clamp(request.timeout_ms, 100, 300000);
    curl_easy_setopt(curl.get(), CURLOPT_URL, request.url.c_str());
    if (request.method != "GET") {
      curl_easy_setopt(curl.get(), CURLOPT_CUSTOMREQUEST, request.method.c_str());
      curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS,
                       request.body.empty() ? "" : request.body.data());
      curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE_LARGE,
                       static_cast<curl_off_t>(request.body.size()));
      if (request.method == "POST") {
        curl_easy_setopt(curl.get(), CURLOPT_POST, 1L);
      }
    }
    if (headers) {
      curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
    }
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, &curl_write_callback);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &context);
    curl_easy_setopt(curl.get(), CURLOPT_HEADERFUNCTION, &curl_header_callback);
    curl_easy_setopt(curl.get(), CURLOPT_HEADERDATA, &context);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, static_cast<long>(timeout));
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(timeout));
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "SafeSentinel/0.1");

    const CURLcode code = curl_easy_perform(curl.get());
    if (code != CURLE_OK) {
      response.error = curl_easy_strerror(code);
      return response;
    }
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    response.status = static_cast<int>(status);
    response.transport_ok = true;
    return response;
  }
};

#else

std::wstring widen(std::string_view text) {
  if (text.empty()) {
    return {};
  }
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                       nullptr, 0);
  if (size <= 0) {
    return {};
  }
  std::wstring out(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
  return out;
}

std::string narrow(const wchar_t* text, std::size_t length) {
  if (length == 0) {
    return {};
  }
  const int size = WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0,
                                       nullptr, nullptr);
  if (size <= 0) {
    return {};
  }
  std::string out(static_cast<std::size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), out.data(), size, nullptr,
                      nullptr);
  return out;
}

struct WinHttpHandle {
  HINTERNET handle = nullptr;
  WinHttpHandle() = default;
  explicit WinHttpHandle(HINTERNET value) : handle(value) {}
  ~WinHttpHandle() {
    if (handle != nullptr) {
      WinHttpCloseHandle(handle);
    }
  }
  WinHttpHandle(const WinHttpHandle&) = delete;
  WinHttpHandle& operator=(const WinHttpHandle&) = delete;
};

std::string winhttp_failure(const char* operation) {
  return std::string(operation) + " failed (Win32 error " + std::to_string(GetLastError()) + ")";
}

class WinHttpClient final : public IHttpClient {
 public:
  HttpResponse send(const HttpRequest& request) override {
    HttpResponse response;
    const ParsedUrl url = parse_url(request.url);
    if (!url.valid) {
      response.error = "invalid URL";
      return response;
    }
    const bool secure = url.scheme == "https";
    WinHttpHandle session(WinHttpOpen(L"SafeSentinel/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (session.handle == nullptr) {
      response.error = winhttp_failure("WinHttpOpen");
      return response;
    }
    const int timeout = std::clamp(request.timeout_ms, 100, 300000);
    WinHttpSetTimeouts(session.handle, timeout, timeout, timeout, timeout);

    const std::wstring host = widen(url.host);
    WinHttpHandle connect(WinHttpConnect(session.handle, host.c_str(),
                                         static_cast<INTERNET_PORT>(url.port), 0));
    if (connect.handle == nullptr) {
      response.error = winhttp_failure("WinHttpConnect");
      return response;
    }
    const std::wstring method = widen(request.method);
    const std::wstring path = widen(url.path);
    WinHttpHandle req(WinHttpOpenRequest(connect.handle, method.c_str(), path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         secure ? WINHTTP_FLAG_SECURE : 0));
    if (req.handle == nullptr) {
      response.error = winhttp_failure("WinHttpOpenRequest");
      return response;
    }
    for (const auto& [name, value] : request.headers) {
      if (name.empty() || name.find_first_of("\r\n:") != std::string::npos ||
          value.find_first_of("\r\n") != std::string::npos) {
        continue;
      }
      const std::wstring header = widen(name + ": " + value);
      WinHttpAddRequestHeaders(req.handle, header.c_str(), static_cast<DWORD>(header.size()),
                               WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    const DWORD body_length = static_cast<DWORD>(request.body.size());
    LPVOID body_pointer = request.body.empty() ? WINHTTP_NO_REQUEST_DATA
                                               : const_cast<char*>(request.body.data());
    if (!WinHttpSendRequest(req.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, body_pointer,
                            body_length, body_length, 0)) {
      response.error = winhttp_failure("WinHttpSendRequest");
      return response;
    }
    if (!WinHttpReceiveResponse(req.handle, nullptr)) {
      response.error = winhttp_failure("WinHttpReceiveResponse");
      return response;
    }

    DWORD status = 0;
    DWORD status_size = sizeof(status);
    if (!WinHttpQueryHeaders(req.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                             WINHTTP_NO_HEADER_INDEX)) {
      response.error = winhttp_failure("WinHttpQueryHeaders(status)");
      return response;
    }
    response.status = static_cast<int>(status);

    wchar_t retry_buffer[128] = {};
    DWORD retry_size = sizeof(retry_buffer);
    if (WinHttpQueryHeaders(req.handle, WINHTTP_QUERY_RETRY_AFTER, WINHTTP_HEADER_NAME_BY_INDEX,
                            retry_buffer, &retry_size, WINHTTP_NO_HEADER_INDEX)) {
      const std::size_t chars =
          wcsnlen(retry_buffer, sizeof(retry_buffer) / sizeof(retry_buffer[0]));
      response.retry_after = narrow(retry_buffer, chars);
    }

    for (;;) {
      char buffer[16384];
      DWORD read = 0;
      if (!WinHttpReadData(req.handle, buffer, static_cast<DWORD>(sizeof(buffer)), &read)) {
        response.error = winhttp_failure("WinHttpReadData");
        return response;
      }
      if (read == 0) {
        break;
      }
      if (response.body.size() < kMaxResponseBodyBytes) {
        const std::size_t remaining = kMaxResponseBodyBytes - response.body.size();
        response.body.append(buffer, std::min<std::size_t>(static_cast<std::size_t>(read),
                                                           remaining));
      }
    }
    response.transport_ok = true;
    return response;
  }
};

#endif

}  // namespace

std::unique_ptr<IHttpClient> create_http_client() {
#ifdef _WIN32
  return std::make_unique<WinHttpClient>();
#else
  static std::once_flag init_flag;
  std::call_once(init_flag, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
  return std::make_unique<CurlHttpClient>();
#endif
}

}  // namespace sentinel::alert
