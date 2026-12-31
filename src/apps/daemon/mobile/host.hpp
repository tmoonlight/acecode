#pragma once
#include "utils/joining_thread.hpp"
#include <string>

namespace acecode {
class SessionRegistry;
class LocalSessionClient;
namespace web { class WebServer; }
namespace daemon {
class MobileHost final {
public:
    MobileHost(SessionRegistry&, LocalSessionClient&, web::WebServer&, std::string home,
               bool dangerous, bool desktop_managed);
    ~MobileHost() { stop(); }
    void stop();
private:
    JoiningThread worker_;
    JoiningThread local_;
    JoiningThread remote_;
};
} // namespace daemon
} // namespace acecode
