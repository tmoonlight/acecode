#include "relay_pass.hpp"
#include "utils/url_encoding.hpp"
#include <ace_mobile/protocol.hpp>

namespace acecode::daemon {
using namespace std::chrono_literals;

std::string pass_account(const std::string& pass) {
    const auto end = pass.find('.');
    if (end == std::string::npos || end % 2) return {};
    std::string body;
    for (size_t i = 0; i < end; i += 2) {
        const int high = utils::percent_hex_digit(pass[i]), low = utils::percent_hex_digit(pass[i + 1]);
        if (high < 0 || low < 0) return {};
        body += static_cast<char>(high * 16 + low);
    }
    const auto data = ace::mobile::Json::parse(body,nullptr,false);
    return data.is_object() ? ace::mobile::text(data,"account") : std::string();
}

RelayPassKeeper::RelayPassKeeper(Ask ask)
    : state_(std::make_shared<State>(std::move(ask))),
      worker_([state = state_](StopToken stop) { keep(*state, std::move(stop)); }) {}

void RelayPassKeeper::keep(State& state, StopToken stop) {
    while (!stop.stop_requested()) {
        std::string host;
        unsigned round = 0;
        {
            std::lock_guard<std::mutex> lock(state.lock);
            host = state.host;
            round = state.round;
        }
        if (!host.empty()) {
            web::RelayPass pass;
            try { pass = state.ask(host); } catch (...) {}
            std::lock_guard<std::mutex> lock(state.lock);
            if (round == state.round) {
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
    ++state_->round;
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
