#pragma once
#include <ace_host/router.hpp>
#include "session/session_client.hpp"
#include "session/scoped_subscription.hpp"
#include <chrono>
#include <deque>
#include <mutex>

namespace acecode {
class LocalSessionClient;
class SessionRegistry;
struct SessionEntry;
namespace daemon {
using ace::mobile::Json;

class SessionBridge final : public ace::mobile::Sessions {
public:
    SessionBridge(SessionRegistry&, LocalSessionClient&, ace::mobile::Database&, Json projects, std::string grant);
    ~SessionBridge() override;
    Json handle(const Json&) override;
    Json poll() override;
private:
    using Clock = std::chrono::steady_clock;
    struct Inbox {
        std::mutex mutex;
        std::deque<SessionEvent> events;
        size_t bytes = 0;
        bool overflow = false;
        void accept(const SessionEvent&);
    };
    SessionRegistry& registry_;
    LocalSessionClient& client_;
    ace::mobile::Ledger ledger_;
    Json projects_;
    std::string grant_;
    std::string workspace_, session_, watch_, epoch_, stream_, before_;
    ScopedSubscription subscription_;
    // Inbox shared with the dispatcher callback, which only holds a weak ref.
    std::shared_ptr<Inbox> inbox_;
    std::weak_ptr<SessionEntry> watched_;
    uint64_t cursor_ = 0;
    Clock::time_point refresh_{};
    Json last_catalog_;
    std::vector<Json> history_;
    std::string path(const std::string&) const;
    Json catalog();
    Json pending(SessionEntry&) const;
    Json action(const Json&);
    std::string message_scope_;
    Json scoped(Json row);
    void read_history(SessionEntry&);
    Json page(size_t end);
    Json watch(const Json&);
    Json snapshot(SessionEntry&);
    void drain(SessionEntry&, Json&);
    void leave();
    std::shared_ptr<SessionEntry> open(const std::string& workspace, const std::string& session);
};
} // namespace daemon
} // namespace acecode
