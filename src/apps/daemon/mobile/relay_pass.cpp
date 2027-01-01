#include "relay_pass.hpp"

namespace acecode::daemon {
using namespace std::chrono_literals;

RelayPassKeeper::RelayPassKeeper(Ask ask)
    : state_(std::make_shared<State>(std::move(ask))),
      worker_([state = state_](StopToken stop) { keep(*state, std::move(stop)); }) {}

void RelayPassKeeper::keep(State& state, StopToken stop) {
    while (!stop.stop_requested()) {
        std::string host;
        {
            std::lock_guard<std::mutex> lock(state.lock);
            host = state.host;
        }
        if (!host.empty()) {
            web::RelayPass pass;
            try { pass = state.ask(host); } catch (...) {}
            std::lock_guard<std::mutex> lock(state.lock);
            if (host == state.host) {
                state.pass = std::move(pass);
                state.asked = true;
            }
        }
        // Asking is cheap while nothing is due. Signing in or out shows at once.
        if (stop.wait_for(host.empty() ? 250ms : 1s)) return;
    }
}

void RelayPassKeeper::want(const std::string& host) {
    std::lock_guard<std::mutex> lock(state_->lock);
    if (host == state_->host) return;
    state_->host = host;
    state_->pass = {};
    state_->asked = host.empty();
}

web::RelayPass RelayPassKeeper::current() const {
    std::lock_guard<std::mutex> lock(state_->lock);
    return state_->pass;
}

void RelayPassKeeper::settle(StopToken stop, std::chrono::milliseconds longest) const {
    const auto end = std::chrono::steady_clock::now() + longest;
    while (std::chrono::steady_clock::now() < end) {
        {
            std::lock_guard<std::mutex> lock(state_->lock);
            if (state_->asked) return;
        }
        if (stop.wait_for(50ms)) return;
    }
}
} // namespace acecode::daemon
