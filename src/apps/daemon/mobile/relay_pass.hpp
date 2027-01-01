#pragma once
#include "utils/joining_thread.hpp"
#include "web/relay_pass.hpp"
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>

namespace acecode::daemon {
// Keeps the pass of this computer at hand. The account service is far away and
// may not answer at all, the connection that serves phones never waits for it.
class RelayPassKeeper {
public:
    using Ask = std::function<web::RelayPass(const std::string& host)>;
    explicit RelayPassKeeper(Ask ask);
    // The number of this computer, empty where no pass belongs.
    void want(const std::string& host);
    web::RelayPass current() const;
    // For the first registration: gives the service a moment to answer once.
    void settle(StopToken stop, std::chrono::milliseconds longest) const;
private:
    const Ask ask_;
    mutable std::mutex lock_;
    std::string host_;
    web::RelayPass pass_;
    bool asked_ = true;
    JoiningThread worker_; // Last: uses everything above.
};
} // namespace acecode::daemon
