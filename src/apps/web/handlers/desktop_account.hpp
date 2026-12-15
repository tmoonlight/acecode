#pragma once

#include "config/config.hpp"
#include "desktop_credentials.hpp"
#include <chrono>

namespace acecode::web {

class DesktopAccount : public std::enable_shared_from_this<DesktopAccount> {
public:
    using Json = nlohmann::json;
    struct Reply { long status; Json data; };
    using Request = std::function<Reply(const std::string&, const Json&, const std::string&)>;
    using Clock = std::chrono::steady_clock;
    using Exclusive = std::function<std::shared_ptr<void>()>;

    explicit DesktopAccount(int port, Request request = send,
        std::function<std::string()> load = load_desktop_refresh,
        std::function<bool(const std::string&)> save = save_desktop_refresh,
        Exclusive exclusive = lock_desktop_refresh);
    Json command(const std::string& action);
    bool callback(const std::string& state, const std::string& code);
    std::shared_ptr<const DesktopCatalog> catalog() const;
    static std::string challenge(const std::string& verifier);

private:
    static Reply send(const std::string& path, const Json& body, const std::string& token);
    bool install(const Json& data);
    bool renew();
    bool update_profile();
    void clear();
    // Takes over the token another ACECode process stored since this one last
    // looked. Whose login it is stays unknown until the next profile response.
    void adopt_stored();
    DesktopAccessToken token_for(std::int64_t id, const std::string& rejected);
    mutable std::mutex mutex_;
    std::string redirect_, verifier_, state_, refresh_, access_, error_;
    Clock::time_point expires_, deadline_;
    Request request_;
    std::function<std::string()> load_;
    std::function<bool(const std::string&)> save_;
    Exclusive exclusive_;
    Json user_, metadata_;
    // Shared with immutable session and tool snapshots.
    std::shared_ptr<const DesktopCatalog> catalog_;
    bool available_ = false, initialized_ = false, persistent_ = true;
    // True while user_ is known to own the current tokens. Cleared when a
    // token is adopted from the shared store, which may hold another account.
    bool identity_confirmed_ = false;
    std::uint64_t revision_ = 0;
};
} // namespace acecode::web
