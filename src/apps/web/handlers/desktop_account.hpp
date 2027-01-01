#pragma once

#include "config/config.hpp"
#include "desktop_credentials.hpp"
#include "web/relay_pass.hpp"
#include <chrono>
#include <ctime>

namespace acecode::web {

// 账号服务对一次换凭证请求的答复:200 换上新的、到期一半再换;403 blocked 是被管理员停用。
// 其它答复一律不动,由调用方按自己定的时间再试。
void read_relay_pass(long status, const nlohmann::json& data, std::time_t now,
                     RelayPass& pass, std::time_t& expires, std::time_t& next);

class DesktopAccount : public std::enable_shared_from_this<DesktopAccount> {
public:
    using Json = nlohmann::json;
    struct Reply { long status; Json data; };
    using Request = std::function<Reply(const std::string&, const Json&, const std::string&)>;
    using Clock = std::chrono::steady_clock;
    using Exclusive = std::function<std::shared_ptr<void>()>;
    using Load = std::function<std::optional<std::string>()>;

    explicit DesktopAccount(int port, Request request = send,
        Load load = load_desktop_refresh,
        std::function<bool(const std::string&)> save = save_desktop_refresh,
        Exclusive exclusive = lock_desktop_refresh,
        std::function<Clock::time_point()> now = Clock::now);
    // File keeping the last loaded model list. Set once before use; without it
    // the list lives in memory only.
    void use_catalog_cache(std::string path) { cache_path_ = std::move(path); }
    // Reads the stored login and its last model list, without any request, so
    // the models are usable while the account service is slow or unreachable.
    void restore();
    Json command(const std::string& action);
    bool callback(const std::string& state, const std::string& code);
    std::shared_ptr<const DesktopCatalog> catalog() const;
    // A login is stored, even while its models could not be loaded. Waits for
    // an account command in progress. False before the first sync.
    bool signed_in() const;
    // 这台电脑登记到手机中继时用的凭证。后台线程反复来问,到期一半才真的去换新的。
    // 只用现成的登录:不续期、不登出、不读凭据库,这些都留给页面同步和模型请求。
    RelayPass relay_pass(const std::string& host, std::time_t now = std::time(nullptr));
    static std::string challenge(const std::string& verifier);
    static Reply send(const std::string& path, const Json& body, const std::string& token);

private:
    bool install(const Json& data);
    bool renew();
    bool renew_locked();
    void logout();
    bool update_profile();
    void clear_local();
    void restore_locked();
    // {"account":{id,username},"profile":{models,images,default_model}}; no
    // tokens and no balance. Null when missing or unusable.
    Json cached_profile() const;
    void store_cached_profile() const;
    std::shared_ptr<const DesktopCatalog> build_catalog(std::int64_t uid, const Json& profile);
    DesktopAccessToken token_for(std::int64_t id, const std::string& rejected);
    mutable std::mutex mutex_;
    std::string redirect_, verifier_, state_, refresh_, access_, error_;
    Clock::time_point expires_, deadline_;
    Request request_;
    Load load_;
    std::function<bool(const std::string&)> save_;
    Exclusive exclusive_;
    std::function<Clock::time_point()> now_;
    std::string cache_path_;
    Json user_, metadata_;
    // Shared with immutable session and tool snapshots.
    std::shared_ptr<const DesktopCatalog> catalog_;
    bool available_ = false, initialized_ = false, persistent_ = true;
    // True while user_ is known to own the current tokens. Cleared when a
    // token is adopted from the shared store, which may hold another account.
    bool identity_confirmed_ = false;
    bool profile_denied_ = false;
    std::uint64_t revision_ = 0;
    // 按系统时间算:合盖睡眠时 steady_clock 在 macOS 上会停。
    struct {
        std::string host;
        RelayPass pass;
        std::int64_t account = 0;
        std::time_t expires = 0, next = 0;
    } pass_;
};
} // namespace acecode::web
