#pragma once
#include "utils/joining_thread.hpp"
#include "web/relay_pass.hpp"
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace acecode::daemon {
// The account a pass names, a pseudonym. Only the relay can tell whether it is genuine.
std::string pass_account(const std::string& pass);

// Keeps the pass of this computer at hand. The account service is far away and
// may not answer at all, the connection that serves phones never waits for it.
class RelayPassKeeper {
public:
    using Ask = std::function<web::RelayPass(const std::string& host)>;
    explicit RelayPassKeeper(Ask ask);
    // The number of this computer, empty where no pass belongs. After that the
    // next answer is one that was asked for later.
    void want(const std::string& host);
    web::RelayPass current() const;
    // For the first registration: gives the service a moment to answer once.
    void settle(StopToken stop, std::chrono::milliseconds longest) const;
private:
    // Shared with the thread, which so needs nothing of the keeper itself.
    struct State {
        explicit State(Ask ask) : ask(std::move(ask)) {}
        const Ask ask;
        std::mutex lock;
        std::string host;
        web::RelayPass pass;
        bool asked = true;
        unsigned round = 0;
    };
    static void keep(State& state, StopToken stop);
    const std::shared_ptr<State> state_;
    JoiningThread worker_;
};
} // namespace acecode::daemon
