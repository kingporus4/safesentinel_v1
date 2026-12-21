#pragma once

#include <memory>

#include "alert/alert_types.hpp"

namespace sentinel::alert {

// Platform HTTP client: WinHTTP on Windows, libcurl on POSIX. Supports http://
// and https:// with system certificate verification, custom request headers,
// binary bodies, timeouts and Retry-After capture.
std::unique_ptr<IHttpClient> create_http_client();

}  // namespace sentinel::alert
