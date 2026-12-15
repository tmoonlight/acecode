#include "desktop_account.hpp"
#include "models_handler.hpp"
#include "config/builtin_model_catalog.hpp"
#include "network/proxy_resolver.hpp"
#include "utils/sha256.hpp"
#include "utils/token.hpp"
#include "utils/url_encoding.hpp"

#include <cpr/cpr.h>
#include <algorithm>
#include <array>

namespace acecode::web {
using Json = nlohmann::json;

DesktopAccount::DesktopAccount(int port, Request request, std::function<std::string()> load,
                               std::function<bool(const std::string&)> save, Exclusive exclusive)
    : redirect_("http://127.0.0.1:" + std::to_string(port) + "/api/desktop/account/callback"),
      request_(std::move(request)), load_(std::move(load)), save_(std::move(save)),
      exclusive_(std::move(exclusive)) {}

DesktopAccount::Reply DesktopAccount::send(const std::string& path, const Json& body,
                                            const std::string& token) {
    const std::string url = "https://acecode.cc/api/desktop/" + path;
    const auto proxy = network::proxy_options_for(url);
    cpr::Session session;
    session.SetUrl(cpr::Url{url});
    session.SetRedirect(cpr::Redirect{false});
    session.SetTimeout(cpr::Timeout{path == "probe" ? 2000 : 10000});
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
    access_ = std::move(access);
    refresh_ = std::move(refresh);
    expires_ = Clock::now() + std::chrono::seconds(std::clamp(data.value("expires_in", 900), 60, 900) - 30);
    persistent_ = save_(refresh_);
    return true;
}

void DesktopAccount::clear() {
    access_.clear();
    refresh_.clear();
    state_.clear();
    verifier_.clear();
    user_ = nullptr;
    metadata_ = nullptr;
    catalog_.reset();
    identity_confirmed_ = false;
    persistent_ = save_("");
    ++revision_;
}

void DesktopAccount::adopt_stored() {
    if (!persistent_) return;
    auto stored = load_();
    if (stored.empty() || stored == refresh_) return;
    refresh_ = std::move(stored);
    access_.clear();
    identity_confirmed_ = false;
}

bool DesktopAccount::renew() {
    if (refresh_.empty()) return false;
    if (!access_.empty() && Clock::now() < expires_) return true;
    // Each renewal replaces the stored token, and the service revokes the whole
    // device when a spent one is sent again. Every ACECode process of this user
    // shares the stored token, so exchange only its latest value, one process
    // at a time.
    const auto exclusive = exclusive_ ? exclusive_() : nullptr;
    for (int attempt = 0; attempt < 2; ++attempt) {
        adopt_stored();
        const auto sent = refresh_;
        auto result = request_("token", {{"grant_type", "refresh_token"}, {"refresh_token", sent}}, {});
        if (result.status == 200 && install(result.data)) return true;
        if (result.status != 401) break;
        // A process that does not take the lock (an older version) may have
        // renewed in between; its token is the live one, not a reason to sign out.
        if (attempt == 0 && persistent_) {
            const auto stored = load_();
            if (!stored.empty() && stored != sent) continue;
        }
        clear();
        error_ = "expired";
        return false;
    }
    error_ = "offline";
    return false;
}

DesktopAccessToken DesktopAccount::token_for(std::int64_t id, const std::string& rejected) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto owner = [this, id] {
        return user_.is_object() && user_.value("id", std::int64_t{}) == id;
    };
    if (!owner()) return {};
    // The service refused exactly the token we would hand back. Renew it; a
    // different current token means another request already did.
    if (!rejected.empty() && rejected == access_) access_.clear();
    const bool ready = renew() && (identity_confirmed_ || update_profile());
    // Signed out meanwhile, or the shared store now holds another account's
    // login: an old session must not spend from a different wallet.
    if (!owner()) return {};
    // The login is intact; only the account service could not be reached.
    if (!ready) return {{}, true};
    return {access_, false};
}

bool DesktopAccount::update_profile() {
    if (!renew()) return false;
    auto result = request_("profile", nullptr, access_);
    if (result.status == 401) {
        // Only the 15-minute token was refused: another process renewed the
        // shared login, or the clock did not advance while the machine slept.
        // The login ends when renewal itself is refused, not here.
        access_.clear();
        if (!renew()) return false;
        result = request_("profile", nullptr, access_);
    }
    if (result.status == 401) {
        // A freshly renewed token is refused as well, so the cause is on the
        // service side (wallet key disabled, account access switched off).
        // Renewal still works; keep the login and its stored credential.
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
    if (uid <= 0 || !u["username"].is_string() || !u["wallet_balance"].is_number_integer()) return false;
    // The catalog names its models and its token source after the account, so
    // an unchanged model list is still stale once the account differs.
    const bool same_account = user_.is_object() && user_.value("id", std::int64_t{}) == uid;
    user_ = {{"id", uid}, {"username", u["username"]}, {"wallet_balance", u["wallet_balance"]}};
    identity_confirmed_ = true;
    error_.clear();
    body.erase("account");
    if (metadata_ == body && catalog_ && same_account) return true;
    auto snapshot = std::make_shared<DesktopCatalog>();
    snapshot->access_token = [weak = weak_from_this(), uid](const std::string& rejected) {
        if (auto service = weak.lock()) return service->token_for(uid, rejected);
        return DesktopAccessToken{};
    };
    snapshot->images = body["images"].get<std::map<std::string, std::string>>();
    auto parsed = parse_openai_models({{"data", body["models"]}});
    apply_acemodel_context_fallbacks(parsed);
    for (const auto& item : body["models"]) {
        if (!item.is_object()) continue;
        auto id = item.value("id", "");
        if (id.empty() || id.size() > 200 || id.find_first_of("\r\n") != std::string::npos) continue;
        ModelProfile m;
        m.name = "(acecode:" + std::to_string(uid) + ") " + id;
        m.provider = "openai";
        m.api_protocol = "responses";
        m.models_dev_provider_id = "acemodel";
        m.model = id;
        m.base_url = DesktopCatalog::endpoint;
        if (parsed.context_windows.count(id)) m.context_window = parsed.context_windows.at(id);
        m.reasoning = parsed.reasoning[id];
        m.capabilities = {"tool_use"};
        if (item.value("vision", false) || find_acemodel_catalog_model(id)) m.capabilities.push_back("vision");
        if (item.contains("input_multiplier") && item["input_multiplier"].is_number())
            snapshot->input_multipliers[id] = item["input_multiplier"].get<double>();
        snapshot->profiles.push_back(std::move(m));
    }
    const auto preferred = body.value("default_model", "aurora");
    auto& profiles = snapshot->profiles;
    auto first = std::find_if(profiles.begin(), profiles.end(),
        [&](const auto& entry) { return entry.model == preferred; });
    if (first != profiles.end()) std::rotate(profiles.begin(), first, first + 1);
    metadata_ = std::move(body);
    catalog_ = std::move(snapshot);
    ++revision_;
    return true;
}

std::shared_ptr<const DesktopCatalog> DesktopAccount::catalog() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return catalog_;
}

Json DesktopAccount::command(const std::string& action) {
    std::lock_guard<std::mutex> lock(mutex_);
    Json output = Json::object();
    if (Clock::now() >= deadline_ && !state_.empty()) {
        state_.clear();
        verifier_.clear();
        error_ = "timeout";
    }
    if (action == "sync") {
        if (!initialized_) {
            refresh_ = load_();
            initialized_ = true;
        }
        auto probe = request_("probe", nullptr, {});
        available_ = probe.status == 200 && probe.data.is_object() && probe.data.value("desktop", 0) == 1;
        if (!refresh_.empty()) update_profile();
        else if (error_ == "offline") error_.clear();
    } else if (action == "login" && available_) {
        state_ = generate_auth_token();
        verifier_ = generate_auth_token();
        deadline_ = Clock::now() + std::chrono::minutes(10);
        error_.clear();
        output["url"] = "https://customers.acecode.cc/customerv2/desktop?client_id=acecode-desktop"
            "&code_challenge_method=S256&code_challenge=" + challenge(verifier_) + "&state=" +
            state_ + "&redirect_uri=" + utils::percent_encode_query_component(redirect_);
    } else if (action == "logout") {
        // Revoke the token that is live now, which another process may have
        // renewed, and keep a concurrent renewal from storing one afterwards.
        const auto exclusive = exclusive_ ? exclusive_() : nullptr;
        if (!refresh_.empty()) adopt_stored();
        auto old = refresh_;
        clear();
        error_.clear();
        if (!old.empty() && request_("revoke", {{"refresh_token", old}}, {}).status != 204)
            error_ = "revoke";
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
    auto verifier = std::move(verifier_);
    if (code.empty()) return false;
    if (code.size() > 128 || code.find_first_not_of(
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_") != std::string::npos) {
        error_ = "exchange";
        return false;
    }
    {
        // A renewal in another process must not store its token over this
        // login. Released before the profile request, which may renew again.
        const auto exclusive = exclusive_ ? exclusive_() : nullptr;
        auto reply = request_("token", {{"grant_type", "authorization_code"}, {"code", code},
            {"code_verifier", verifier}, {"redirect_uri", redirect_}}, {});
        if (!refresh_.empty()) adopt_stored();
        auto previous = refresh_;
        if (reply.status != 200 || !install(reply.data)) {
            error_ = "exchange";
            return false;
        }
        initialized_ = true;
        user_ = nullptr;
        metadata_ = nullptr;
        catalog_.reset();
        identity_confirmed_ = false;
        ++revision_;
        if (!previous.empty()) request_("revoke", {{"refresh_token", previous}}, {});
    }
    return update_profile();
}
} // namespace acecode::web
