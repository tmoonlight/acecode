#pragma once
#include "utils/joining_thread.hpp"
#include <string>

namespace acecode {
class SessionRegistry;
class LocalSessionClient;
namespace daemon {
void serve_local_phones(StopToken, SessionRegistry&, LocalSessionClient&, const std::string& home);
} // namespace daemon
} // namespace acecode
