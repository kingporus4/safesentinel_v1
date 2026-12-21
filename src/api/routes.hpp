#pragma once

#include <httplib.h>

#include "api/api_context.hpp"

namespace sentinel::api {

// Registers every /api/* endpoint (Section 18.2) and the HTML entry pages on
// the given server. `context` must outlive the server.
void register_routes(httplib::Server& server, ApiContext& context);

}  // namespace sentinel::api
