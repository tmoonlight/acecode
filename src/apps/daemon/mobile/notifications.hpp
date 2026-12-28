#pragma once
#include <ace_host/database.hpp>
#include "session/session_client.hpp"
#include <map>

namespace acecode {
class SessionRegistry;
namespace daemon {
class Notifications {
public:
    void check(SessionRegistry&, SessionClient&, ace::mobile::Database&);
private:
    std::map<std::string,std::string> previous_;
};
} // namespace daemon
} // namespace acecode
