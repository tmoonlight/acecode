#pragma once
#include <ace_host/router.hpp>
#include "session/session_client.hpp"
#include "session/scoped_subscription.hpp"
#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <optional>

namespace acecode {
class LocalSessionClient;
class SessionRegistry;
struct SessionEntry;
namespace web { class WebServer; }
namespace daemon {
using ace::mobile::Json;

// One section of the desktop sidebar: a project, or the tasks without one.
struct SessionGroup {
    std::string id;     // What the phone calls it.
    std::string hash;   // Workspace hash, empty for tasks.
    std::string cwd;    // Empty for tasks: each has its own directory.
    bool tasks = false;
};

// Everything a bridge borrows from run_worker, which outlives the host threads.
struct BridgeServices {
    SessionRegistry& registry;
    LocalSessionClient& client;
    web::WebServer& server;
    ace::mobile::Database& database;
};

class SessionBridge final : public ace::mobile::Sessions {
public:
    SessionBridge(const BridgeServices&, const Json& grant);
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
    web::WebServer& server_;
    ace::mobile::Ledger ledger_;
    // The local network and a cloud computer mirror the desktop: every
    // permission mode, scheduled runs and all. Any other relay grant keeps the
    // narrower first-release policy.
    const bool local_;
    const bool everything_;
    std::string grant_;
    std::map<std::string,std::string> granted_; // Workspace hash to phone id, unless everything_.
    std::map<std::string,SessionGroup> groups_;
    std::string workspace_, session_, watch_, epoch_, stream_, before_, mode_;
    ScopedSubscription subscription_;
    // Inbox shared with the dispatcher callback, which only holds a weak ref.
    std::shared_ptr<Inbox> inbox_;
    std::weak_ptr<SessionEntry> watched_;
    uint64_t cursor_ = 0;
    Clock::time_point refresh_{};
    Json last_catalog_;
    std::vector<Json> history_;
    std::optional<SessionGroup> group(const std::string& workspace);
    bool accessible(const SessionEntry&, const SessionGroup&) const;
    Json catalog();
    Json row(const Json& item, const SessionGroup&);
    Json pending(SessionEntry&) const;
    Json action(const Json&);
    std::string create(const SessionGroup&, const Json& request, const std::string& id);
    void set_mode(const Json&);
    void mark_read(const SessionEntry&);
    // Files this conversation produced. The phone names one by id, never by path.
    std::map<std::string,std::string> files_;
    Json last_outputs_;
    bool outputs_due_ = false;
    Json outputs(const SessionEntry&);
    Json file(const Json&);
    // Photos and files on their way from the phone, until a message takes them.
    struct Upload { std::string name, mime, bytes; uint64_t size = 0; };
    std::map<std::string,Upload> uploads_;
    Json upload(const Json&);
    std::optional<Json> store(const Json& ids, const SessionEntry&);
    // The composer: model, depth, swarm, expert, goal, usage and the next
    // message suggested once a turn has ended.
    std::string controls_;
    Json goal_;
    bool goal_due_ = true;
    Clock::time_point controls_due_{};
    bool turn_ended_ = true;
    std::string completion_, suggestion_;
    Clock::time_point suggestion_until_{};
    const std::string& suggestion(const SessionEntry&);
    struct Sent { std::string error; bool command = false; };
    Json options(const Json&);
    Json mention(const Json&);
    Json configure(const Json&);
    Json controls(const SessionEntry&);
    Sent submit(const SessionEntry&, const Json& request, const std::string& id);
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
