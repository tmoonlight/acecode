#include "relay_pass.hpp"

namespace acecode::daemon {
using namespace std::chrono_literals;

RelayPassKeeper::RelayPassKeeper(Ask ask) : ask_(std::move(ask)), worker_([this](StopToken stop) {
    while (!stop.stop_requested()) {
        std::string host;
        {
            std::lock_guard<std::mutex> lock(lock_);
            host = host_;
        }
        if (!host.empty()) {
            web::RelayPass pass;
            try { pass = ask_(host); } catch (...) {}
            std::lock_guard<std::mutex> lock(lock_);
            if (host == host_) {
                pass_ = std::move(pass);
                asked_ = true;
            }
        }
        // Asking is cheap while nothing is due. Signing in or out shows at once.
        if (stop.wait_for(host.empty() ? 250ms : 1s)) return;
    }
}) {}

void RelayPassKeeper::want(const std::string& host) {
    std::lock_guard<std::mutex> lock(lock_);
    if (host == host_) return;
    host_ = host;
    pass_ = {};
    asked_ = host.empty();
}

web::RelayPass RelayPassKeeper::current() const {
    std::lock_guard<std::mutex> lock(lock_);
    return pass_;
}

void RelayPassKeeper::settle(StopToken stop, std::chrono::milliseconds longest) const {
    const auto end = std::chrono::steady_clock::now() + longest;
    while (std::chrono::steady_clock::now() < end) {
        {
            std::lock_guard<std::mutex> lock(lock_);
            if (asked_) return;
        }
        if (stop.wait_for(50ms)) return;
    }
}
} // namespace acecode::daemon
