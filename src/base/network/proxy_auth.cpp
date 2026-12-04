#include "proxy_auth.hpp"

#include "utils/logger.hpp"

#include <cpr/curlholder.h>
#include <cpr/response.h>
#include <cpr/session.h>
#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <thread>

namespace acecode::network {
namespace {

using Clock = std::chrono::steady_clock;
constexpr std::chrono::minutes kDismissQuietPeriod{10};

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

// scheme://host[:port]/ —— 只留来源,不带路径与查询(搜索词在里面)。
std::string origin_of(const std::string& url) {
    const auto scheme_end = url.find("://");
    if (scheme_end == std::string::npos) return {};
    const auto authority_end = url.find_first_of("/?#", scheme_end + 3);
    std::string authority = url.substr(scheme_end + 3, authority_end == std::string::npos
                                                           ? std::string::npos
                                                           : authority_end - scheme_end - 3);
    if (const auto at = authority.rfind('@'); at != std::string::npos) authority.erase(0, at + 1);
    if (authority.empty()) return {};
    return lower(url.substr(0, scheme_end)) + "://" + lower(authority) + "/";
}

struct AuthState {
    std::mutex mu;
    std::map<std::string, ProxyAuthPending> pending;
    std::map<std::string, Clock::time_point> dismissed_until;
    std::map<std::string, std::string> probe_url;
    std::atomic<std::uint64_t> failures{0};
    std::atomic<std::uint64_t> resolved{0};
    ProxyAuthListener listener;
    std::optional<ProxyCredentialStore> store_override;
};

AuthState& state() {
    static AuthState s;
    return s;
}

std::optional<ProxyCredentialStore> store_override() {
    std::lock_guard<std::mutex> lk(state().mu);
    return state().store_override;
}

bool same_credential(const std::optional<ProxyCredential>& a,
                     const std::optional<ProxyCredential>& b) {
    if (a.has_value() != b.has_value()) return false;
    return !a || (a->username == b->username && a->password == b->password);
}

} // namespace

std::string proxy_credential_key(const std::string& proxy_url) {
    const auto scheme_end = proxy_url.find("://");
    const std::string scheme = scheme_end == std::string::npos
                                   ? std::string("http")
                                   : lower(proxy_url.substr(0, scheme_end));
    std::string rest = scheme_end == std::string::npos ? proxy_url : proxy_url.substr(scheme_end + 3);
    if (const auto end = rest.find_first_of("/?#"); end != std::string::npos) rest.resize(end);
    if (const auto at = rest.rfind('@'); at != std::string::npos) rest.erase(0, at + 1);
    if (rest.empty()) return {};
    std::string host;
    std::string port;
    if (rest.front() == '[') {
        const auto close = rest.find(']');
        if (close == std::string::npos) return {};
        host = rest.substr(0, close + 1);
        if (close + 1 < rest.size() && rest[close + 1] == ':') port = rest.substr(close + 2);
    } else {
        const auto colon = rest.rfind(':');
        host = colon == std::string::npos ? rest : rest.substr(0, colon);
        if (colon != std::string::npos) port = rest.substr(colon + 1);
    }
    if (host.empty()) return {};
    if (port.empty()) {
        port = scheme == "https" ? "443" : scheme.rfind("socks", 0) == 0 ? "1080" : "80";
    }
    if (!std::all_of(port.begin(), port.end(), [](unsigned char c) { return std::isdigit(c); })) {
        return {};
    }
    return lower(host) + ":" + port;
}

std::optional<ProxyCredential> load_proxy_credential(const std::string& key) {
    if (key.empty()) return std::nullopt;
    if (auto injected = store_override()) return injected->load ? injected->load(key) : std::nullopt;
    return platform_load_proxy_credential(key);
}

bool save_proxy_credential(const std::string& key, const ProxyCredential& credential,
                           std::string* error) {
    if (key.empty() || credential.username.empty()) {
        if (error) *error = "missing proxy or username";
        return false;
    }
    if (auto injected = store_override()) {
        return injected->save && injected->save(key, credential, error);
    }
    return platform_save_proxy_credential(key, credential, error);
}

bool erase_proxy_credential(const std::string& key) {
    if (key.empty()) return false;
    if (auto injected = store_override()) return injected->erase && injected->erase(key);
    return platform_erase_proxy_credential(key);
}

void set_proxy_credential_store_for_testing(std::optional<ProxyCredentialStore> store) {
    std::lock_guard<std::mutex> lk(state().mu);
    state().store_override = std::move(store);
}

ProxyOptions proxy_options_with_sign_in(const std::string& target_url) {
    ProxyOptions options = proxy_options_for(target_url);
    if (options.resolved.url.empty() || options.auth.has("https") || options.auth.has("http")) {
        return options;
    }
    if (auto saved = load_proxy_credential(proxy_credential_key(options.resolved.url))) {
        options.auth = cpr::ProxyAuthentication{
            {"http", cpr::EncodedAuthentication{saved->username, saved->password}},
            {"https", cpr::EncodedAuthentication{saved->username, saved->password}},
        };
        options.stored_credential = true;
    }
    return options;
}

std::string proxy_auth_scheme_names(long mask) {
    static const std::pair<long, const char*> kSchemes[] = {
        {static_cast<long>(CURLAUTH_NEGOTIATE), "Negotiate"},
        {static_cast<long>(CURLAUTH_NTLM), "NTLM"},
        {static_cast<long>(CURLAUTH_DIGEST), "Digest"},
        {static_cast<long>(CURLAUTH_BASIC), "Basic"},
    };
    std::string names;
    for (const auto& [bit, name] : kSchemes) {
        if (!(mask & bit)) continue;
        if (!names.empty()) names += ", ";
        names += name;
    }
    return names;
}

bool is_proxy_auth_failure(long status_code, long connect_code, const std::string& error_message) {
    if (status_code == 407 || connect_code == 407) return true;
    return error_message.find("response 407") != std::string::npos;
}

bool proxy_auth_uses_current_login() {
#if defined(_WIN32)
    return true;
#elif defined(__APPLE__)
    // 取决于这份 libcurl 是否链接了系统的 Kerberos 库。没带时设置 Negotiate 也不会有
    // 任何应答,不如如实报告「什么都没试」。
    static const bool supported = [] {
        const curl_version_info_data* info = curl_version_info(CURLVERSION_NOW);
        return info != nullptr && (info->features & CURL_VERSION_GSSAPI) != 0 &&
               (info->features & CURL_VERSION_SPNEGO) != 0;
    }();
    return supported;
#else
    return false;
#endif
}

void apply_proxy_options(cpr::Session& session, const ProxyOptions& options) {
    session.SetProxies(options.proxies);
    session.SetProxyAuth(options.auth);
    session.SetSslOptions(build_ssl_options(options));
    const std::string& proxy = options.resolved.url;
    if (proxy.empty()) return;
    const std::string scheme = lower(proxy.substr(0, proxy.find("://")));
    if (scheme != "http" && scheme != "https") return; // SOCKS 的用户名密码由 libcurl 直接处理
    CURL* handle = session.GetCurlHolder()->handle;
    if (options.auth.has("https") || options.auth.has("http")) {
        // 有凭据:在代理给出的方式里选最安全的那个(NTLM / Negotiate 优先于 Basic)。
        curl_easy_setopt(handle, CURLOPT_PROXYAUTH, static_cast<long>(CURLAUTH_ANY));
        return;
    }
#if defined(_WIN32)
    // 没有凭据:用当前登录的 Windows 账号(SSPI)回应 NTLM / Negotiate 质询,
    // 等同 curl 的 `--proxy-ntlm -U :`。代理只接受 Basic 时仍是 407,由调用方弹窗。
    curl_easy_setopt(handle, CURLOPT_PROXYAUTH,
                     static_cast<long>(CURLAUTH_NEGOTIATE | CURLAUTH_NTLM));
    curl_easy_setopt(handle, CURLOPT_PROXYUSERPWD, ":");
#elif defined(__APPLE__)
    // 没有凭据:用系统里当前登录的 Kerberos 票据回应 Negotiate 质询,等同 curl 的
    // `--proxy-negotiate -U :`,不涉及用户名和密码。只开 Negotiate:没有可用的登录
    // 身份去应答 NTLM。没有票据、或代理不提 Negotiate 时仍是 407,由调用方弹窗。
    if (proxy_auth_uses_current_login()) {
        curl_easy_setopt(handle, CURLOPT_PROXYAUTH, static_cast<long>(CURLAUTH_NEGOTIATE));
        curl_easy_setopt(handle, CURLOPT_PROXYUSERPWD, ":");
    }
#endif
}

bool note_proxy_auth_result(cpr::Session& session, const ProxyOptions& options,
                            const cpr::Response& response) {
    if (options.resolved.url.empty()) return false;
    long connect_code = 0;
    curl_easy_getinfo(session.GetCurlHolder()->handle, CURLINFO_HTTP_CONNECTCODE, &connect_code);
    if (!is_proxy_auth_failure(response.status_code, connect_code, response.error.message)) {
        return false;
    }
    long offered = 0;
    curl_easy_getinfo(session.GetCurlHolder()->handle, CURLINFO_PROXYAUTH_AVAIL, &offered);
    std::string tried = "nothing";
    if (options.stored_credential) {
        tried = "saved sign-in";
    } else if (options.auth.has("https") || options.auth.has("http")) {
        tried = "credentials in the proxy address";
    } else {
#if defined(_WIN32)
        tried = "Windows account";
#elif defined(__APPLE__)
        if (proxy_auth_uses_current_login()) tried = "Kerberos ticket of the current login";
#endif
    }
    report_proxy_auth_required(options.resolved.url, response.url.str(), options.stored_credential,
                               proxy_auth_scheme_names(offered), tried);
    return true;
}

bool report_proxy_auth_required(const std::string& proxy_url, const std::string& target_url,
                                bool used_saved_credential, const std::string& offered,
                                const std::string& tried) {
    const std::string key = proxy_credential_key(proxy_url);
    if (key.empty()) return false;
    auto& s = state();
    s.failures.fetch_add(1);
    ProxyAuthListener listener;
    ProxyAuthPending pending;
    bool already_pending = false;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (auto origin = origin_of(target_url); !origin.empty()) s.probe_url[key] = origin;
        const auto dismissed = s.dismissed_until.find(key);
        if (dismissed != s.dismissed_until.end() && Clock::now() < dismissed->second) return false;
        if (const auto found = s.pending.find(key); found != s.pending.end()) {
            // 已送达过就不再推。没送达(daemon 刚启动时地区探测先撞到 407,页面还没
            // 连上)则这次再推一次,否则之后的搜索看到「等待中但未送达」既不弹窗也不等。
            if (found->second.delivered || !s.listener) return found->second.delivered;
            already_pending = true;
            pending = found->second;
        } else {
            pending.key = key;
            pending.rejected_saved = used_saved_credential;
            pending.offered = offered;
            s.pending[key] = pending;
        }
        listener = s.listener;
    }
    if (already_pending) {
        const int delivered = listener(pending);
        std::lock_guard<std::mutex> lk(s.mu);
        if (auto found = s.pending.find(key); found != s.pending.end()) {
            found->second.delivered = found->second.delivered || delivered > 0;
        }
        return delivered > 0;
    }
    if (auto saved = load_proxy_credential(key)) {
        pending.username_hint = saved->username;
        // 保存的账号被拒就立即删掉:公司代理多半对接域账号,错误密码被每个请求反复
        // 发送会把账号锁住。弹窗预填用户名,让用户重新输入。
        if (used_saved_credential) erase_proxy_credential(key);
    }
    // 内网排查只能拍照:一行写清代理给了哪些方式、这次用什么应答的。
    LOG_INFO("[proxy] " + key + " requires authentication (HTTP 407); proxy offers: " +
             (offered.empty() ? std::string("unknown") : offered) +
             "; tried: " + (tried.empty() ? std::string("unknown") : tried) +
             (used_saved_credential ? "; saved sign-in was rejected and removed" : ""));
    const int delivered = listener ? listener(pending) : 0;
    std::lock_guard<std::mutex> lk(s.mu);
    if (auto found = s.pending.find(key); found != s.pending.end()) {
        found->second.username_hint = pending.username_hint;
        found->second.delivered = delivered > 0;
    }
    return delivered > 0;
}

std::optional<ProxyAuthPending> pending_proxy_auth() {
    std::lock_guard<std::mutex> lk(state().mu);
    if (state().pending.empty()) return std::nullopt;
    return state().pending.begin()->second;
}

std::string proxy_auth_probe_url(const std::string& key) {
    std::lock_guard<std::mutex> lk(state().mu);
    const auto found = state().probe_url.find(key);
    return found == state().probe_url.end() ? std::string{} : found->second;
}

void resolve_proxy_auth(const std::string& key) {
    std::lock_guard<std::mutex> lk(state().mu);
    state().pending.erase(key);
    state().dismissed_until.erase(key);
    state().resolved.fetch_add(1);
}

void dismiss_proxy_auth(const std::string& key) {
    std::lock_guard<std::mutex> lk(state().mu);
    state().pending.erase(key);
    state().dismissed_until[key] = Clock::now() + kDismissQuietPeriod;
}

std::uint64_t proxy_auth_failure_count() {
    return state().failures.load();
}

std::uint64_t proxy_auth_resolution_count() {
    return state().resolved.load();
}

bool wait_for_proxy_credential(const std::string& key,
                               const std::optional<ProxyCredential>& previous,
                               std::uint64_t resolved_since,
                               std::chrono::milliseconds timeout,
                               const std::atomic<bool>* abort) {
    auto& s = state();
    const auto deadline = Clock::now() + timeout;
    auto next_store_check = Clock::now();
    while (Clock::now() < deadline) {
        if (abort && abort->load()) return false;
        if (s.resolved.load() != resolved_since) return true;
        {
            std::lock_guard<std::mutex> lk(s.mu);
            const auto dismissed = s.dismissed_until.find(key);
            if (!s.pending.count(key) && dismissed != s.dismissed_until.end() &&
                Clock::now() < dismissed->second) {
                return false;
            }
        }
        // 另一个工作区的 daemon 弹窗里保存的凭据只在存储里看得到。
        if (Clock::now() >= next_store_check) {
            if (!same_credential(load_proxy_credential(key), previous)) return true;
            next_store_check = Clock::now() + std::chrono::milliseconds(500);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

void set_proxy_auth_listener(ProxyAuthListener listener) {
    std::lock_guard<std::mutex> lk(state().mu);
    state().listener = std::move(listener);
}

void reset_proxy_auth_state_for_testing() {
    std::lock_guard<std::mutex> lk(state().mu);
    state().pending.clear();
    state().dismissed_until.clear();
    state().probe_url.clear();
    state().failures.store(0);
    state().resolved.store(0);
}

} // namespace acecode::network
