#pragma once
#include "utils/joining_thread.hpp"
#include "utils/lifetime_token.hpp"
#include <string>

namespace acecode::desktop {
class WebHost;

class MobilePairingBridge final {
public:
    MobilePairingBridge(WebHost& host, const std::string& home);
    ~MobilePairingBridge();
private:
    ReapingThreadSet workers_;
    LifetimeToken lifetime_;
};
} // namespace acecode::desktop
