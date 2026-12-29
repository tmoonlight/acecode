#pragma once
#include "utils/joining_thread.hpp"
#include <string>

namespace acecode {
class SessionRegistry;
class LocalSessionClient;
namespace web { class WebServer; }
namespace daemon {
void serve_local_phones(StopToken, SessionRegistry&, LocalSessionClient&, web::WebServer&, const std::string& home);
} // namespace daemon
} // namespace acecode
