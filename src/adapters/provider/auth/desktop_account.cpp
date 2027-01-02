#include "desktop_account.hpp"
#include "config/account_models.hpp"
#include "config/builtin_model_catalog.hpp"
#include "network/proxy_resolver.hpp"
#include "provider/openai_model_list.hpp"
#include "utils/logger.hpp"
#include "utils/paths.hpp"
#include "utils/sha256.hpp"
#include "utils/state_file.hpp"
#include "utils/text.hpp"
#include "utils/token.hpp"
#include "utils/url_encoding.hpp"
#include "utils/utf8_path.hpp"

#include <cpr/cpr.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <stdexcept>
#include <string_view>

namespace acecode {
using Json = nlohmann::json;

namespace {

constexpr char terminal_redirect[] = "urn:acecode:terminal";

// ACEProxy maps max back to xhigh before GPT 5.6. Daybreak is a 5.6 alias.
bool supports_gpt_max_effort(std::string_view id) {
    if (id.rfind("gpt-daybreak-", 0) == 0) return true;
    id.remove_prefix(4); // gpt-
    const auto version = id.substr(0, id.find('-'));
    const auto end = version.data() + version.size();
    unsigned major = 0, minor = 0;
    const auto [dot, error] = std::from_chars(version.data(), end, major);
    if (error != std::errc{} || (dot != end && *dot != '.')) return false;
    if (major != 5 || dot == end) return major > 5;
    const auto parsed = std::from_chars(dot + 1, end, minor);
    return parsed.ec == std::errc{} && parsed.ptr == end && minor >= 6;
}

void set_account_capabilities(ModelProfile& profile, const Json& item) {
    const auto id = utils::ascii_lower(profile.model);
    const bool gpt = id.rfind("gpt-", 0) == 0 && id.rfind("gpt-image", 0) != 0;
    profile.capabilities = {"tool_use"};
    // The desktop catalog also sends vision=false when image input is unknown.
    if (gpt || item.value("vision", false) || find_acemodel_catalog_model(id)) {
        profile.capabilities.push_back("vision");
    }
    if (!gpt) return;
    if (!profile.reasoning) {
        auto& reasoning = profile.reasoning.emplace();
        reasoning.supported = true;
        reasoning.default_enabled = true;
        reasoning.supported_efforts = {"low", "medium", "high", "xhigh"};
        if (supports_gpt_max_effort(id)) reasoning.supported_efforts.push_back("max");
    }
    profile.capabilities.push_back("reasoning");
}

bool has_models(const Json& profile) {
    return profile.is_object() && profile.contains("models") &&
           profile["models"].is_array() && !profile["models"].empty();
}

} // namespace

std::shared_ptr<DesktopAccount> DesktopAccount::open(int port) {
    auto account = std::make_shared<DesktopAccount>(port);
    account->use_catalog_cache(path_to_utf8(
        path_from_utf8(get_acecode_dir()) / "cache" / "desktop-models.json"));
    account->share_access(load_desktop_access, save_desktop_access);
    return account;
}

DesktopAccount::DesktopAccount(int port, Request request, Load load,
                               std::function<bool(const std::string&)> save, Exclusive exclusive,
                               std::function<Clock::time_point()> now)
    : redirect_("http://127.0.0.1:" + std::to_string(port) + "/api/desktop/account/callback"),
      request_(std::move(request)), load_(std::move(load)), save_(std::move(save)),
      exclusive_(std::move(exclusive)), now_(std::move(now)) {}

DesktopAccount::Reply DesktopAccount::send(const std::string& path, const Json& body,
                                            const std::string& token) {
    const std::string url = "https://acecode.cc/api/desktop/" + path;
    const auto proxy = network::proxy_options_for(url);
    cpr::Session session;
    session.SetUrl(cpr::Url{url});
    session.SetRedirect(cpr::Redirect{false});
    // relay 在后台服务退出时会被等,不能拖太久。
    session.SetTimeout(cpr::Timeout{path == "probe" ? 2000 : path == "relay" ? 5000 : 10000});
    session.SetProxies(proxy.proxies);
    session.SetProxyAuth(proxy.auth);
    session.SetSslOptions(network::build_ssl_options(proxy));
    cpr::Header headers{{"Accept", "application/json"}, {"Content-Type", "application/json"}};
    if (!token.empty()) headers["Authorization"] = "Bearer " + token;
    session.SetHeader(headers);
    if (!body.is_null()) session.SetBody(cpr::Body{body.dump()});
    const auto response = body.is_null() ? session.Get() : session.Post();
    return {response.status_code, Json::parse(response.text, nullptr, false)};
}

std::string DesktopAccount::challenge(const std::string& verifier) {
    const auto hex = sha256_hex(verifier);
    std::array<std::uint8_t, 32> bytes{};
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        bytes[i] = static_cast<std::uint8_t>(utils::percent_hex_digit(hex[i * 2]) * 16 +
                                             utils::percent_hex_digit(hex[i * 2 + 1]));
    }
    return base64url_no_pad(bytes.data(), bytes.size());
}

bool DesktopAccount::install(const Json& data) {
    if (!data.is_object() || !data.contains("access_token") || !data.at("access_token").is_string() ||
        !data.contains("refresh_token") || !data.at("refresh_token").is_string()) return false;
    auto access = data.at("access_token").get<std::string>();
    auto refresh = data.at("refresh_token").get<std::string>();
    if (access.rfind("acd_", 0) || refresh.rfind("acr_", 0) ||
        access.size() != 47 || refresh.size() != 47) return false;
    constexpr std::int64_t max_seconds = 15 * 24 * 3600;
    if (data.contains("expires_in") && !data["expires_in"].is_number_integer()) return false;
    const auto ttl = (std::min)(data.value("expires_in", std::int64_t{900}), max_seconds);
    if (ttl <= 0) return false;
    access_ = std::move(access);
    refresh_ = std::move(refresh);
    expires_ = now_() + std::chrono::seconds(ttl - (std::min)(std::int64_t{30}, ttl / 2));
    refused_.clear();
    if (persistent_) persistent_ = save_(refresh_);
    if (persistent_ && save_access_) {
        const auto issued = static_cast<std::int64_t>(std::time(nullptr));
        save_access_(Json{{"refresh", sha256_hex(refresh_)}, {"access", access_},
                          {"issued", issued}, {"expires", issued + ttl}}.dump());
    }
    return true;
}

// Takes the access token that belongs to refresh_, if another process or an
// earlier run of this one left a usable one.
bool DesktopAccount::adopt_access() {
    if (!load_access_ || refresh_.empty()) return false;
    const auto shared = Json::parse(load_access_(), nullptr, false);
    const auto text = [&shared](const char* name) {
        return shared.is_object() && shared.contains(name) && shared[name].is_string()
            ? shared[name].get<std::string>() : std::string{};
    };
    const auto number = [&shared](const char* name) {
        return shared.contains(name) && shared[name].is_number_integer() ? shared[name].get<std::int64_t>() : 0;
    };
    const auto access = text("access");
    if (access.size() != 47 || access == refused_ || text("refresh") != sha256_hex(refresh_)) return false;
    // By the clock of the system: the process that renewed may be long gone.
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    const auto age = now - number("issued"), left = number("expires") - now;
    // A login ends 30 days after its last renewal. Renewing once a day keeps a
    // computer signed in that is used every now and then.
    constexpr std::int64_t day = 24 * 3600;
    if (age < 0 || age >= day || left <= 60 || left > 15 * day) return false;
    access_ = access;
    expires_ = now_() + std::chrono::seconds(left - 30);
    return true;
}

void DesktopAccount::refuse_access() {
    refused_ = access_;
    access_.clear();
}

void DesktopAccount::clear_local() {
    access_.clear();
    refresh_.clear();
    state_.clear();
    verifier_.clear();
    user_ = nullptr;
    metadata_ = nullptr;
    catalog_.reset();
    identity_confirmed_ = false;
    profile_denied_ = false;
    ++revision_;
}

bool DesktopAccount::renew() {
    if (refresh_.empty()) return false;
    if (!access_.empty() && now_() < expires_) return true;
    const auto exclusive = exclusive_ ? exclusive_() : nullptr;
    if (exclusive_ && !exclusive) {
        error_ = "offline";
        return false;
    }
    return renew_locked();
}

bool DesktopAccount::renew_locked() {
    // A consumed refresh token revokes the device on reuse. Never fall back to
    // process memory if the shared store could not be read.
    error_ = "offline";
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (persistent_) {
            auto stored = load_();
            if (!stored) return false;
            if (stored->empty()) {
                clear_local();
                error_ = "expired";
                return false;
            }
            if (*stored != refresh_) {
                refresh_ = std::move(*stored);
                access_.clear();
                identity_confirmed_ = false;
            }
            if (adopt_access()) {
                error_.clear();
                return true;
            }
        }
        const auto sent = refresh_;
        auto result = request_("token", {{"grant_type", "refresh_token"}, {"refresh_token", sent}}, {});
        if (result.status == 200 && install(result.data)) {
            error_.clear();
            return true;
        }
        if (result.status != 401) return false;
        if (persistent_) {
            // An older client might have replaced the credential without locking.
            const auto stored = load_();
            if (!stored) return false;
            if (!stored->empty() && *stored != sent) continue;
            if (*stored == sent) save_("");
        }
        clear_local();
        error_ = "expired";
        return false;
    }
    return false;
}

void DesktopAccount::logout() {
    const auto exclusive = exclusive_ ? exclusive_() : nullptr;
    if (exclusive_ && !exclusive) {
        error_ = "offline";
        return;
    }
    error_.clear();
    if (refresh_.empty()) {
        clear_local();
        return;
    }
    if (persistent_) {
        const auto stored = load_();
        if (!stored) {
            error_ = "offline";
            return;
        }
        if (stored->empty()) {
            clear_local();
            store_cached_profile();
            return;
        }
        if (*stored != refresh_ && !renew_locked()) return;
    }
    // The shared credential can change owners. Check even after a failed save
    // left an adopted login in memory only.
    if (!identity_confirmed_) {
        const auto uid = user_.is_object() ? user_.value("id", std::int64_t{}) : 0;
        if (!uid) {
            clear_local();
            return;
        }
        // A login restored from disk has no access token until its first renewal.
        if (access_.empty() && !renew_locked()) return;
        auto reply = request_("profile", nullptr, access_);
        if (reply.status == 401) {
            refuse_access();
            if (!renew_locked()) return;
            reply = request_("profile", nullptr, access_);
        }
        if (reply.status != 200 || !reply.data.is_object() ||
            !reply.data.contains("account") || !reply.data["account"].is_object()) {
            error_ = "offline";
            return;
        }
        if (reply.data["account"].value("id", std::int64_t{}) != uid) {
            clear_local();
            return;
        }
    }
    if (persistent_) {
        const auto latest = load_();
        if (!latest || *latest != refresh_ || !save_("")) {
            error_ = "offline";
            return;
        }
    }
    const auto old = refresh_;
    clear_local();
    store_cached_profile();
    if (request_("revoke", {{"refresh_token", old}}, {}).status != 204) error_ = "revoke";
}

DesktopAccessToken DesktopAccount::token_for(std::int64_t id, const std::string& rejected) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto owner = [this, id] {
        return user_.is_object() && user_.value("id", std::int64_t{}) == id;
    };
    if (!owner()) return {};
    // The service refused exactly the token we would hand back. Renew it; a
    // different current token means another request already did.
    if (!rejected.empty() && rejected == access_) refuse_access();
    if (profile_denied_) return {{}, false, true};
    const bool ready = renew() && (identity_confirmed_ || update_profile());
    // Signed out meanwhile, or the shared store now holds another account's
    // login: an old session must not spend from a different wallet.
    if (!owner()) return {};
    // A rejected profile is terminal for this call. A transport failure can retry.
    if (!ready) return {{}, !profile_denied_, profile_denied_};
    return {access_, false};
}

bool DesktopAccount::update_profile() {
    if (!renew()) return false;
    auto result = request_("profile", nullptr, access_);
    if (result.status == 401) {
        // Only the access token was refused: another process renewed the
        // shared login, or the clock did not advance while the machine slept.
        // The login ends when renewal itself is refused, not here.
        refuse_access();
        if (!renew()) return false;
        result = request_("profile", nullptr, access_);
    }
    if (result.status == 401 || result.status == 403) {
        // A freshly renewed token is refused as well, so the cause is on the
        // service side (wallet key disabled, account access switched off).
        // Keep the login, but stop model retries until the next successful sync.
        profile_denied_ = true;
        error_ = "offline";
        return false;
    }
    auto& body = result.data;
    if (result.status != 200 || !body.is_object() || !body["account"].is_object() ||
        !body["models"].is_array() || !body["images"].is_object()) {
        error_ = "offline";
        return false;
    }
    auto& u = body["account"];
    const auto uid = u.value("id", std::int64_t{});
    if (uid <= 0 || !u["username"].is_string() || !u["wallet_balance"].is_number_integer()) {
        error_ = "offline";
        return false;
    }
    // The catalog names its models and its token source after the account, so
    // an unchanged model list is still stale once the account differs.
    const bool same_account = user_.is_object() && user_.value("id", std::int64_t{}) == uid;
    user_ = {{"id", uid}, {"username", u["username"]}, {"wallet_balance", u["wallet_balance"]}};
    profile_denied_ = false;
    identity_confirmed_ = true;
    error_.clear();
    body.erase("account");
    if (!has_models(body)) {
        // The service lists only models whose upstream is usable right now, so a
        // successful reply can be empty for a while. Keep the last list we had.
        auto last = same_account ? metadata_ : Json();
        if (!has_models(last)) {
            const auto cached = cached_profile();
            if (cached.is_object() && cached["account"]["id"] == uid) last = cached["profile"];
        }
        if (has_models(last)) {
            LOG_WARN("[desktop-account] service returned no models, keeping the last " +
                     std::to_string(last["models"].size()));
            body["models"] = last["models"];
            body.erase("default_model");
            if (last.contains("default_model")) body["default_model"] = last["default_model"];
        }
    }
    if (metadata_ == body && catalog_ && same_account) return true;
    auto snapshot = build_catalog(uid, body);
    if (same_account && catalog_) {
        std::string missing;
        for (const auto& old : catalog_->profiles) {
            const auto& now = snapshot->profiles;
            if (std::none_of(now.begin(), now.end(),
                    [&](const auto& entry) { return entry.model == old.model; }))
                missing += " " + old.model;
        }
        if (!missing.empty()) {
            LOG_WARN("[desktop-account] models " + std::to_string(catalog_->profiles.size()) + " -> " +
                     std::to_string(snapshot->profiles.size()) + ", no longer listed:" + missing);
        }
    }
    metadata_ = std::move(body);
    catalog_ = std::move(snapshot);
    ++revision_;
    if (has_models(metadata_)) store_cached_profile();
    return true;
}

std::shared_ptr<const DesktopCatalog> DesktopAccount::build_catalog(std::int64_t uid, const Json& body) {
    auto snapshot = std::make_shared<DesktopCatalog>();
    snapshot->access_token = [weak = weak_from_this(), uid](const std::string& rejected) {
        if (auto service = weak.lock()) return service->token_for(uid, rejected);
        return DesktopAccessToken{};
    };
    snapshot->images = body.at("images").get<std::map<std::string, std::string>>();
    auto parsed = parse_openai_models({{"data", body.at("models")}});
    apply_acemodel_context_fallbacks(parsed);
    for (const auto& item : body.at("models")) {
        if (!item.is_object()) continue;
        auto id = item.value("id", "");
        if (id.empty() || id.size() > 200 || id.find_first_of("\r\n") != std::string::npos) continue;
        ModelProfile m;
        m.name = account_model_name(uid, id);
        m.provider = "openai";
        m.api_protocol = "responses";
        m.models_dev_provider_id = "acemodel";
        m.model = id;
        m.base_url = DesktopCatalog::endpoint;
        if (parsed.context_windows.count(id)) m.context_window = parsed.context_windows.at(id);
        m.reasoning = parsed.reasoning[id];
        set_account_capabilities(m, item);
        if (item.contains("input_multiplier") && item["input_multiplier"].is_number())
            snapshot->input_multipliers[id] = item["input_multiplier"].get<double>();
        snapshot->profiles.push_back(std::move(m));
    }
    const auto preferred = body.value("default_model", "aurora");
    auto& profiles = snapshot->profiles;
    auto first = std::find_if(profiles.begin(), profiles.end(),
        [&](const auto& entry) { return entry.model == preferred; });
    if (first != profiles.end()) std::rotate(profiles.begin(), first, first + 1);
    return snapshot;
}

Json DesktopAccount::cached_profile() const {
    if (cache_path_.empty()) return nullptr;
    auto cached = read_state_json_at(cache_path_);
    const auto valid = [&cached] {
        if (!cached.is_object() || !cached.contains("account") || !cached.contains("profile")) return false;
        const auto& account = cached["account"];
        const auto& profile = cached["profile"];
        return account.is_object() && account.contains("id") && account["id"].is_number_integer() &&
               account["id"] > 0 && account.contains("username") && account["username"].is_string() &&
               has_models(profile) && profile.contains("images") && profile["images"].is_object();
    };
    return valid() ? std::move(cached) : Json();
}

void DesktopAccount::store_cached_profile() const {
    if (cache_path_.empty()) return;
    // Signed out: leave nothing about the account behind.
    Json next = Json::object();
    if (user_.is_object() && metadata_.is_object()) {
        next = {{"account", {{"id", user_["id"]}, {"username", user_["username"]}}},
                {"profile", metadata_}};
    }
    update_state_json_at(cache_path_, [&next](Json& state) {
        if (state == next) return false;
        state = next;
        return true;
    });
}

void DesktopAccount::restore() {
    std::lock_guard<std::mutex> lock(mutex_);
    restore_locked();
}

void DesktopAccount::restore_locked() {
    if (initialized_) return;
    const auto stored = load_();
    if (!stored) {
        error_ = "offline";
        return;
    }
    refresh_ = *stored;
    initialized_ = true;
    if (refresh_.empty()) return;
    adopt_access();
    // identity_confirmed_ stays false: the shared login may belong to another
    // account by now, and token_for() checks that before handing out a token.
    try {
        auto cached = cached_profile();
        if (!cached.is_object()) return;
        const auto uid = cached["account"]["id"].get<std::int64_t>();
        catalog_ = build_catalog(uid, cached["profile"]);
        user_ = {{"id", uid}, {"username", cached["account"]["username"]}, {"wallet_balance", nullptr}};
        metadata_ = std::move(cached["profile"]);
        ++revision_;
    } catch (const Json::exception& error) {
        catalog_.reset();
        LOG_WARN(std::string("[desktop-account] ignored the stored model list: ") + error.what());
    }
}

std::shared_ptr<const DesktopCatalog> DesktopAccount::catalog() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return catalog_;
}

bool DesktopAccount::signed_in() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !refresh_.empty();
}

void read_relay_pass(long status, const Json& data, std::time_t now,
                     RelayPass& pass, std::time_t& expires, std::time_t& next) {
    if (!data.is_object()) return;
    const auto number = [&data](const char* name) {
        return data.contains(name) && data[name].is_number_integer() ? data[name].get<std::int64_t>() : -1;
    };
    if (status == 403 && data.contains("error") && data["error"] == "blocked" && number("until") >= 0) {
        pass.value.clear();
        pass.blocked = number("until");
        next = now + 60; // 恢复以后不用等太久。
        return;
    }
    const auto seconds = number("expires_in");
    if (status != 200 || seconds <= 0 || seconds > 30 * 24 * 3600 || !data.contains("pass") ||
        !data["pass"].is_string() || data["pass"].get_ref<const std::string&>().size() > 2048) return;
    pass.value = data["pass"].get<std::string>();
    pass.blocked.reset();
    expires = now + static_cast<std::time_t>(seconds);
    next = now + static_cast<std::time_t>(seconds / 2);
}

RelayPass DesktopAccount::relay_pass(const std::string& host, std::time_t now) {
    std::string access;
    std::int64_t uid = 0;
    const auto owner = [this] {
        return !refresh_.empty() && user_.is_object() ? user_.value("id", std::int64_t{}) : 0;
    };
    const auto current = [this, now] {
        return RelayPass{true, now < pass_.expires ? pass_.pass.value : std::string{}, pass_.pass.blocked};
    };
    {
        std::lock_guard<std::mutex> lock(mutex_);
        uid = owner();
        if (uid <= 0 || pass_.host != host || pass_.account != uid) pass_ = {};
        // Signed in, but nobody could tell so far to which account.
        if (uid <= 0) return {!refresh_.empty(), {}, {}};
        pass_.host = host;
        pass_.account = uid;
        // 身份没核对过、令牌过期时先等着,页面下一次同步会处理。
        if (now < pass_.next || !identity_confirmed_ || access_.empty() || now_() >= expires_) return current();
        pass_.next = now + 300; // 这次要是没成,五分钟后再试。
        access = access_;
    }
    // 不持锁去问:模型请求取令牌也要这把锁,不能被它拖住。
    const auto reply = request_("relay", {{"host", host}}, access);
    std::lock_guard<std::mutex> lock(mutex_);
    if (owner() != uid) return {};
    if (pass_.host == host) read_relay_pass(reply.status, reply.data, now, pass_.pass, pass_.expires, pass_.next);
    return current();
}

Json DesktopAccount::command(const std::string& action) {
    std::lock_guard<std::mutex> lock(mutex_);
    Json output = Json::object();
    if (Clock::now() >= deadline_ && !state_.empty()) {
        state_.clear();
        verifier_.clear();
        error_ = "timeout";
    }
    if (action == "sync" || action == "refresh") {
        // Perhaps another process signed in meanwhile.
        if (refresh_.empty()) initialized_ = false;
        restore_locked();
        long probed = 0;
        if (action == "sync") {
            const auto probe = request_("probe", nullptr, {});
            probed = probe.status;
            available_ = probe.status == 200 && probe.data.is_object() && probe.data.value("desktop", 0) == 1;
        }
        if (refresh_.empty()) {
            if (initialized_ && error_ == "offline") error_.clear();
        } else if (!update_profile()) {
            LOG_WARN("[desktop-account] sync failed: probe=" + std::to_string(probed) +
                     " error=" + error_ + " models=" +
                     std::to_string(catalog_ ? catalog_->profiles.size() : 0));
        }
    } else if (action == "login" && available_) {
        state_ = generate_auth_token();
        verifier_ = generate_auth_token();
        deadline_ = Clock::now() + std::chrono::minutes(10);
        error_.clear();
        output["url"] = "https://customers.acecode.cc/customerv2/desktop?client_id=acecode-desktop"
            "&code_challenge_method=S256&code_challenge=" + challenge(verifier_) + "&state=" +
            state_ + "&redirect_uri=" + utils::percent_encode_query_component(redirect_);
    } else if (action == "logout") {
        logout();
    } else if (action == "cancel") {
        state_.clear();
        verifier_.clear();
        error_.clear();
    }
    output.update({{"available", available_}, {"pending", !state_.empty()}, {"account", user_},
                   {"persistent", persistent_}, {"error", error_}, {"revision", revision_}});
    return output;
}

bool DesktopAccount::callback(const std::string& state, const std::string& code) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state.empty() || state != state_ || Clock::now() >= deadline_) return false;
    state_.clear();
    const auto verifier = std::move(verifier_);
    verifier_.clear();
    if (code.empty() || exchange(code, verifier, redirect_) != Exchange::Done) return false;
    return update_profile();
}

std::string DesktopAccount::terminal_page() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (terminal_verifier_.empty()) terminal_verifier_ = generate_auth_token();
    return "https://customers.acecode.cc/customerv2/desktop?client_id=acecode-terminal"
        "&code_challenge_method=S256&code_challenge=" + challenge(terminal_verifier_) +
        "&redirect_uri=" + terminal_redirect;
}

bool DesktopAccount::redeem(const std::string& code) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (terminal_verifier_.empty()) return false;
    const auto result = exchange(code, terminal_verifier_, terminal_redirect);
    if (result == Exchange::Refused) return false;
    if (result == Exchange::Failed) throw std::runtime_error("the account service cannot be reached");
    terminal_verifier_.clear();
    update_profile();
    return true;
}

// Trades an authorization code for the login of this computer.
DesktopAccount::Exchange DesktopAccount::exchange(const std::string& code, const std::string& verifier,
                                                  const std::string& redirect) {
    error_ = "exchange";
    if (code.empty() || code.size() > 128 || code.find_first_not_of(
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_") != std::string::npos)
        return Exchange::Refused;
    // A renewal in another process must not store its token over this login.
    // Released before the profile request, which may renew again.
    const auto exclusive = exclusive_ ? exclusive_() : nullptr;
    const auto stored = exclusive_ && !exclusive ? std::nullopt : load_();
    if (!stored) {
        error_ = "offline";
        return Exchange::Failed;
    }
    // Only retire the login this process was using, never an unrelated one.
    const auto previous = !persistent_ || *stored == refresh_ ? refresh_ : std::string{};
    const auto reply = request_("token", {{"grant_type", "authorization_code"}, {"code", code},
        {"code_verifier", verifier}, {"redirect_uri", redirect}}, {});
    if (reply.status == 400 || reply.status == 401) return Exchange::Refused;
    const bool was_persistent = persistent_;
    persistent_ = true;
    if (reply.status != 200 || !install(reply.data)) {
        persistent_ = was_persistent;
        return Exchange::Failed;
    }
    error_.clear();
    initialized_ = true;
    profile_denied_ = false;
    user_ = nullptr;
    metadata_ = nullptr;
    catalog_.reset();
    identity_confirmed_ = false;
    ++revision_;
    if (!previous.empty()) request_("revoke", {{"refresh_token", previous}}, {});
    return Exchange::Done;
}
} // namespace acecode
