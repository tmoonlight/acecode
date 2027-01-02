#pragma once

#include "config/config.hpp"
#include "desktop_credentials.hpp"
#include "relay_pass.hpp"
#include <chrono>
#include <ctime>

namespace acecode {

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

    // The account of this process, with the login of this computer. port is that
    // of the web server, to which the browser returns after callback sign-ins.
    static std::shared_ptr<DesktopAccount> open(int port = 0);
    explicit DesktopAccount(int port, Request request = send,
        Load load = load_desktop_refresh,
        std::function<bool(const std::string&)> save = save_desktop_refresh,
        Exclusive exclusive = lock_desktop_refresh,
        std::function<Clock::time_point()> now = Clock::now);
    // File keeping the last loaded model list. Set once before use; without it
    // the list lives in memory only.
    void use_catalog_cache(std::string path) { cache_path_ = std::move(path); }
    // Keeps the access token where the other processes of this computer find it.
    // Without it each of them has to renew, which voids the one the others hold.
    void share_access(std::function<std::string()> load, std::function<void(const std::string&)> save) {
        load_access_ = std::move(load);
        save_access_ = std::move(save);
    }
    // Reads the stored login and its last model list, without any request, so
    // the models are usable while the account service is slow or unreachable.
    void restore();
    // sync, refresh, status, login, cancel or logout. refresh is sync without asking
    // whether a page may offer the sign-in: nobody signed in, nothing requested.
    Json command(const std::string& action);
    bool callback(const std::string& state, const std::string& code);
    // Sign-in from a terminal: the page opens in any browser on any device and
    // shows a code, which the owner types in. The address stays good until the
    // code is redeemed.
    std::string terminal_page();
    // False when the code is wrong or too old. Throws when the login could not
    // be completed for another reason. The models may still be missing after it.
    bool redeem(const std::string& code);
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
    enum class Exchange { Done, Refused, Failed };
    Exchange exchange(const std::string& code, const std::string& verifier, const std::string& redirect);
    bool install(const Json& data);
    bool adopt_access();
    void refuse_access();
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
    std::string redirect_, verifier_, state_, terminal_verifier_, refresh_, access_, error_;
    std::string refused_; // The access token the service took last exception to.
    Clock::time_point expires_, deadline_;
    Request request_;
    Load load_;
    std::function<bool(const std::string&)> save_;
    Exclusive exclusive_;
    std::function<std::string()> load_access_;
    std::function<void(const std::string&)> save_access_;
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
} // namespace acecode
