#include "notifications.hpp"
#include "present.hpp"
#include "session_host/session_registry.hpp"
#include "session/permission_prompter.hpp"
#include <filesystem>

namespace acecode::daemon {
using namespace ace::mobile;
void Notifications::check(SessionRegistry& registry, SessionClient& client, Database& db) {
    auto devices = db.get("devices");
    if (std::none_of(devices.begin(),devices.end(),[](const Json& device) {
        return !text(device,"token").empty();
    })) {
        previous_.clear();
        return;
    }
    std::map<std::string,std::string> current;
    Json notifications = Json::array();
    for (const auto& info : client.list_sessions()) {
        auto entry = registry.acquire(info.id);
        if (!entry || !presentation::accessible(*entry,info.cwd)) continue;
        std::string state = info.busy ? "running" : "idle";
        if (entry->prompter && !entry->prompter->snapshot_pending_requests().empty()) state = "attention";
        if (entry->ask_prompter && !entry->ask_prompter->snapshot_pending_requests().empty()) state = "attention";
        const auto workspace = digest(info.cwd).substr(0,32);
        for (const auto& device : devices) {
            if (text(device,"token").empty() || !device.at("projects").contains(workspace) ||
                device.at("projects").at(workspace) != info.cwd) continue;
            const auto grant = text(device,"grant");
            const auto locator = digest(grant + "/" + workspace + "/" + info.id);
            current[locator] = state;
            auto before = previous_.find(locator);
            if (before == previous_.end() || before->second == state || state == "running") continue;
            notifications.push_back({{"grant",grant},{"locator",locator},{"time",now()}});
        }
    }
    previous_ = std::move(current);
    if (notifications.empty()) return;
    db.write([store = std::ref(db), notifications = std::move(notifications)] {
        auto queue = store.get().get("notifications");
        for (const auto& item : notifications) {
            if (queue.size() >= 128) queue.erase(queue.begin());
            queue[text(item,"locator")] = item;
        }
        store.get().put("notifications",queue);
        return Json(true);
    });
}
} // namespace acecode::daemon
