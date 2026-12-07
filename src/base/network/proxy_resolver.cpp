// 系统代理解析器 —— 平台无关核心。平台特定的 auto_detect 实现在
// proxy_resolver_posix.cpp(Linux)、proxy_resolver_mac.cpp 或 proxy_resolver_win.cpp。
//
// 设计要点见 openspec/changes/respect-system-proxy/design.md。

#include "proxy_resolver.hpp"

#include "tcp_probe.hpp"
#include "utils/encoding.hpp"
#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cctype>
#include <regex>
#include <sstream>

namespace acecode::network {

namespace {

std::string trim(const std::string& s) {
    auto begin = s.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return "";
    auto end = s.find_last_not_of(" \t\r\n");
    return s.substr(begin, end - begin + 1);
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// 从 URL 抽出 scheme(小写)。"https://...".scheme = "https"。无 scheme → "".
std::string scheme_of(const std::string& url) {
    auto pos = url.find("://");
    if (pos == std::string::npos) return "";
    return to_lower(url.substr(0, pos));
}

// 抽出 host(去 scheme/port/path/auth)。"https://user:pw@a.b:443/path" → "a.b".
std::string host_of(const std::string& url) {
    std::string rest = url;
    auto sp = rest.find("://");
    if (sp != std::string::npos) rest = rest.substr(sp + 3);
    const auto authority_end = rest.find_first_of("/?#");
    if (authority_end != std::string::npos) rest.resize(authority_end);
    auto at = rest.find('@');
    if (at != std::string::npos) rest = rest.substr(at + 1);
    if (!rest.empty() && rest.front() == '[') {
        const auto close = rest.find(']');
        return close == std::string::npos ? std::string{} : to_lower(rest.substr(1, close - 1));
    }
    auto end = rest.find_first_of("/:?#");
    if (end != std::string::npos) rest = rest.substr(0, end);
    return to_lower(rest);
}

// 从 URL 抽出 port。无显式 port → 按 scheme 默认(http=80, https=443,
// socks*/socks=1080)。无法解析 → 0。
int port_of(const std::string& url) {
    auto sp = url.find("://");
    if (sp == std::string::npos) return 0;
    auto rest = url.substr(sp + 3);
    auto at = rest.find('@');
    if (at != std::string::npos) rest = rest.substr(at + 1);
    // 找 port:host[:port][/...]
    auto path_or_q = rest.find_first_of("/?#");
    std::string hostport = (path_or_q == std::string::npos) ? rest : rest.substr(0, path_or_q);
    auto colon = hostport.rfind(':');
    if (colon != std::string::npos) {
        std::string p = hostport.substr(colon + 1);
        try {
            int v = std::stoi(p);
            if (v > 0 && v <= 65535) return v;
        } catch (...) {}
    }
    std::string scheme = to_lower(url.substr(0, sp));
    if (scheme == "https") return 443;
    if (scheme == "http")  return 80;
    if (scheme.rfind("socks", 0) == 0) return 1080;
    return 0;
}

// 从 URL 抽出 user:pass(若有)。返回 (username, password);
// 无凭据 → ("", "")。
std::pair<std::string, std::string> userinfo_of(const std::string& url) {
    auto sp = url.find("://");
    if (sp == std::string::npos) return {"", ""};
    auto rest = url.substr(sp + 3);
    auto at = rest.find('@');
    if (at == std::string::npos) return {"", ""};
    auto creds = rest.substr(0, at);
    auto colon = creds.find(':');
    if (colon == std::string::npos) return {creds, ""};
    return {creds.substr(0, colon), creds.substr(colon + 1)};
}

std::mutex& system_pac_fn_mu() {
    static std::mutex m;
    return m;
}

AutoDetectFn& auto_detect_override() {
    static AutoDetectFn fn;
    return fn;
}

SystemPacFn& system_pac_fn_override() {
    static SystemPacFn fn;
    return fn;
}

SystemProxyChangeFn& system_proxy_change_override() {
    static SystemProxyChangeFn fn;
    return fn;
}

bool system_proxy_changed() {
    SystemProxyChangeFn override_fn;
    {
        std::lock_guard<std::mutex> lk(system_pac_fn_mu());
        override_fn = system_proxy_change_override();
    }
    return override_fn ? override_fn() : consume_system_proxy_change();
}

// 只含 `*` 的通配匹配(`*` 匹配任意长度,含空)。两侧都已转小写。
bool wildcard_match(const std::string& pattern, const std::string& text) {
    std::size_t p = 0, t = 0;
    std::size_t star = std::string::npos, resume = 0;
    while (t < text.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            resume = t;
        } else if (p < pattern.size() && pattern[p] == text[t]) {
            ++p;
            ++t;
        } else if (star != std::string::npos) {
            p = star + 1;
            t = ++resume;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

std::string pac_failure_key(const ResolvedProxy& system) {
    return std::string(system.pac_auto_detect ? "auto|" : "-|") + system.pac_url;
}

// 「上次结论」按协议 + 主机记:PAC 脚本看的就是这两样(https 的路径本来也不交给脚本)。
std::string pac_host_key(const std::string& target_url) {
    const std::string scheme = scheme_of(target_url);
    return (scheme.empty() ? std::string("https") : scheme) + "|" + host_of(target_url);
}

// 记住的主机数上限。到了就整表清空重记,最近一次的代理另存,不受影响。
constexpr std::size_t kPacKnownResultsMax = 512;

// 不带点的内网短名:按脚本的通行写法(isPlainHostName)一定是直连。私有网段的 IP
// 在求值 PAC 之前就按 local-direct 直连了,到不了用它的地方。
bool is_plain_host_name(const std::string& host) {
    return !host.empty() && host.find('.') == std::string::npos &&
           host.find(':') == std::string::npos;
}

// PAC 求值失败或在失败记忆期内:退回 auto_detect() 找到的系统手填代理。
// 系统设置里的「不走代理的地址」只作用于手填代理(PAC 自己决定直连)。
ResolvedProxy manual_fallback_for(const ResolvedProxy& system, const std::string& target_host) {
    if (system.url.empty()) return {"", system.source.empty() ? "none" : system.source};
    if (host_matches_no_proxy(target_host, system.bypass)) return {"", "no_proxy"};
    return {system.url, system.source, system.bypass};
}

} // anonymous namespace

std::chrono::seconds pac_failure_retry_after(bool has_script_url, bool has_fallback_proxy,
                                             int failure_streak) {
    if (has_script_url && !has_fallback_proxy && failure_streak <= 1) {
        return kPacFirstFailureRetryAfter;
    }
    return kPacFailureRetryAfter;
}

void set_system_pac_for_testing(SystemPacFn fn) {
    std::lock_guard<std::mutex> lk(system_pac_fn_mu());
    system_pac_fn_override() = std::move(fn);
}

void set_auto_detect_for_testing(AutoDetectFn fn) {
    std::lock_guard<std::mutex> lk(system_pac_fn_mu());
    auto_detect_override() = std::move(fn);
}

void set_system_proxy_change_for_testing(SystemProxyChangeFn fn) {
    std::lock_guard<std::mutex> lk(system_pac_fn_mu());
    system_proxy_change_override() = std::move(fn);
}

std::optional<ResolvedProxy> proxy_from_environment(const std::string& target_scheme) {
    // HTTPS 目标优先走 HTTPS_PROXY,然后 ALL_PROXY,再退到 HTTP_PROXY;
    // 其它目标走 HTTP_PROXY → ALL_PROXY → HTTPS_PROXY(libcurl 风格)。
    const bool secure = to_lower(target_scheme) == "https";
    const std::vector<const char*> ordered =
        secure ? std::vector<const char*>{"HTTPS_PROXY", "https_proxy", "ALL_PROXY", "all_proxy",
                                          "HTTP_PROXY", "http_proxy"}
               : std::vector<const char*>{"HTTP_PROXY", "http_proxy", "ALL_PROXY", "all_proxy",
                                          "HTTPS_PROXY", "https_proxy"};
    for (const char* name : ordered) {
        const std::string value = getenv_utf8(name);
        if (value.empty()) continue;
        std::string norm = normalize_proxy_url(value);
        if (!norm.empty()) return ResolvedProxy{std::move(norm), std::string("env:") + name};
    }
    return std::nullopt;
}

SystemPacFn current_system_pac() {
    std::lock_guard<std::mutex> lk(system_pac_fn_mu());
    if (system_pac_fn_override()) return system_pac_fn_override();
    return [](bool auto_detect, const std::string& pac_url, const std::string& target_url) {
        return evaluate_system_pac(auto_detect, pac_url, target_url);
    };
}

std::string redact_credentials(const std::string& url) {
    auto sp = url.find("://");
    if (sp == std::string::npos) return url;
    auto at = url.find('@', sp + 3);
    if (at == std::string::npos) return url;
    auto creds_start = sp + 3;
    auto colon = url.find(':', creds_start);
    if (colon == std::string::npos || colon >= at) {
        // user-only 凭据没有密码 → 不脱敏
        return url;
    }
    return url.substr(0, colon + 1) + "***" + url.substr(at);
}

std::string normalize_proxy_url(const std::string& raw) {
    std::string s = trim(raw);
    if (s.empty()) return "";
    // 拒绝包含空格的 URL —— libcurl 会失败而且通常意味着用户填错了。
    if (s.find(' ') != std::string::npos) return "";

    if (s.find("://") == std::string::npos) {
        s = "http://" + s;
    }
    // 简单结构校验:scheme + host[:port],scheme 必须是 http/https/socks5 之一。
    auto sp = s.find("://");
    if (sp == 0) return ""; // "://host" 不接受
    std::string scheme = to_lower(s.substr(0, sp));
    static const std::vector<std::string> ok_schemes = {
        "http", "https", "socks4", "socks4a", "socks5", "socks5h"};
    if (std::find(ok_schemes.begin(), ok_schemes.end(), scheme) == ok_schemes.end()) {
        return "";
    }
    auto rest = s.substr(sp + 3);
    if (rest.empty()) return "";
    // 确保 host 不为空
    auto at = rest.find('@');
    auto host_start = (at != std::string::npos) ? at + 1 : 0;
    if (host_start >= rest.size()) return "";
    auto host_end = rest.find_first_of("/:?#", host_start);
    auto host = rest.substr(host_start, (host_end == std::string::npos) ? std::string::npos
                                                                         : host_end - host_start);
    if (trim(host).empty()) return "";
    return s;
}

std::vector<std::string> parse_no_proxy(const std::string& csv) {
    std::vector<std::string> out;
    std::stringstream ss(csv);
    std::string item;
    while (std::getline(ss, item, ',')) {
        item = trim(item);
        if (!item.empty()) out.push_back(to_lower(item));
    }
    return out;
}

bool host_matches_no_proxy(const std::string& host,
                           const std::vector<std::string>& list) {
    if (host.empty()) return false;
    std::string h = to_lower(host);
    for (const auto& raw : list) {
        if (raw == "*") return true;
        if (raw == "<local>" && h.find('.') == std::string::npos) return true;
        if (raw.rfind("*.", 0) == 0 && h.size() > raw.size() - 1 &&
            h.compare(h.size() - raw.size() + 1, raw.size() - 1, raw.substr(1)) == 0) return true;
        if (raw == h) return true;
        // 网段(`10.0.0.0/8`、`169.254/16`):只对 IP 字面量生效,不参与下面的后缀规则。
        if (raw.find('/') != std::string::npos) {
            if (host_matches_cidr(h, raw)) return true;
            continue;
        }
        // 其它位置带 `*`(`192.168.*`、`*corp.com`):按通配匹配整个主机名。
        if (raw.find('*') != std::string::npos) {
            if (wildcard_match(raw, h)) return true;
            continue;
        }
        // `.foo.com` → 后缀匹配 `bar.foo.com`,但不匹配 `foo.com`
        if (!raw.empty() && raw.front() == '.') {
            if (h.size() > raw.size() && h.compare(h.size() - raw.size(), raw.size(), raw) == 0) {
                return true;
            }
            // 进一步:`.foo.com` 也接受 `foo.com` 自身(libcurl 兼容)
            std::string bare = raw.substr(1);
            if (h == bare) return true;
            continue;
        }
        // 裸名 `foo.com`:也匹配 `bar.foo.com`(libcurl 兼容)
        if (h.size() > raw.size() &&
            h[h.size() - raw.size() - 1] == '.' &&
            h.compare(h.size() - raw.size(), raw.size(), raw) == 0) {
            return true;
        }
    }
    return false;
}

void ProxyResolver::rebuild_no_proxy_list_unlocked() {
    no_proxy_list_ = parse_no_proxy(cfg_.proxy_no_proxy);
    // POSIX/Windows env 上的 NO_PROXY 也合并进来(只在 auto 模式有意义)。
    if (cfg_.proxy_mode == "auto") {
        for (const char* k : {"NO_PROXY", "no_proxy"}) {
            std::string v = getenv_utf8(k);
            if (!v.empty()) {
                auto extra = parse_no_proxy(v);
                no_proxy_list_.insert(no_proxy_list_.end(), extra.begin(), extra.end());
            }
        }
    }
}

void ProxyResolver::init(const NetworkConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    cfg_ = cfg;
    auto_cache_valid_ = false;
    session_override_ = SessionOverride::None;
    session_override_url_.clear();
    fallback_active_ = false;
    fallback_original_url_.clear();
    fallback_original_source_.clear();
    fallback_reason_.clear();
    clear_pac_state_unlocked();
    forget_pac_results_unlocked();
    rebuild_no_proxy_list_unlocked();
}

void ProxyResolver::refresh() {
    std::lock_guard<std::mutex> lk(mu_);
    auto_cache_valid_ = false; // 下次 effective() 时重新探测
    // 清 fallback 状态:refresh 语义是"重判一切",让 probe 重新决定。
    clear_fallback_unlocked();
    clear_pac_state_unlocked();
    rebuild_no_proxy_list_unlocked();
    // 重跑探测;调用持锁版本避免重入。
    probe_and_maybe_fallback_unlocked();
}

void ProxyResolver::reconfigure(const NetworkConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    if (cfg == cfg_) return;
    cfg_ = cfg;
    auto_cache_valid_ = false;
    clear_fallback_unlocked();
    clear_pac_state_unlocked();
    forget_pac_results_unlocked();
    rebuild_no_proxy_list_unlocked();
    LOG_INFO("[proxy] network settings changed: mode=" + cfg_.proxy_mode);
}

void ProxyResolver::clear_pac_state_unlocked() {
    pac_failure_key_.clear();
    pac_failure_until_ = {};
    pac_failure_streak_ = 0;
    reset_system_pac_state();
}

void ProxyResolver::forget_pac_results_unlocked() const {
    pac_memory_key_.clear();
    pac_known_results_.clear();
    pac_last_proxy_ = {};
    pac_last_proxy_retry_at_ = {};
}

void ProxyResolver::remember_pac_result_unlocked(const std::string& key,
                                                 const std::string& target_url,
                                                 const ResolvedProxy& result) const {
    if (pac_memory_key_ != key) {
        forget_pac_results_unlocked();
        pac_memory_key_ = key;
    }
    if (pac_known_results_.size() >= kPacKnownResultsMax) pac_known_results_.clear();
    pac_known_results_[pac_host_key(target_url)] = ResolvedProxy{result.url, result.source};
    if (!result.url.empty()) pac_last_proxy_ = ResolvedProxy{result.url, result.source};
}

ResolvedProxy ProxyResolver::pac_failure_fallback(const ResolvedProxy& system,
                                                  const std::string& target_url) const {
    const std::string target_host = host_of(target_url);
    // 系统里手填了代理:沿用原规则(与 Chromium 一致),不看记忆。
    if (!system.url.empty()) return manual_fallback_for(system, target_host);

    const std::string key = pac_failure_key(system);
    const std::string host_key = pac_host_key(target_url);
    std::string last_proxy;
    bool probe_enabled = false;
    int probe_timeout_ms = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (pac_memory_key_ != key) return manual_fallback_for(system, target_host);
        // 这个主机求值成功过:沿用那次的结论。脚本说过直连的内网主机(模型服务多半
        // 在这里)继续直连,不能因为脚本一时取不到就改走外网代理。
        if (const auto known = pac_known_results_.find(host_key);
            known != pac_known_results_.end()) {
            return {known->second.url, kPacLastKnownSource};
        }
        last_proxy = pac_last_proxy_.url;
        probe_enabled = cfg_.proxy_probe_enabled;
        probe_timeout_ms = cfg_.proxy_probe_timeout_ms;
    }
    if (last_proxy.empty()) return manual_fallback_for(system, target_host);

    // 没求值过的主机:直连连得上就直连(和改动前一样),连不上才用最近一次的代理。
    // 只配了脚本的内网里公网域名连解析都过不了,这一步很快就有结论。
    bool direct = is_plain_host_name(target_host);
    if (!direct && probe_enabled) {
        const int port = port_of(target_url);
        direct = port > 0 && current_tcp_probe()(target_host, port, probe_timeout_ms).reason ==
                                 TcpProbeReason::Ok;
    }
    ResolvedProxy guess{direct ? std::string() : last_proxy, kPacLastKnownSource};
    {
        // 记下来,失败记忆期内同一主机的后续请求不再探测;下次求值成功会覆盖它。
        std::lock_guard<std::mutex> lk(mu_);
        if (pac_memory_key_ == key) {
            if (pac_known_results_.size() >= kPacKnownResultsMax) pac_known_results_.clear();
            pac_known_results_[host_key] = guess;
        }
    }
    return guess;
}

bool ProxyResolver::remembered_pac_proxy_usable_unlocked(const ResolvedProxy& resolved) {
    if (!cfg_.proxy_probe_enabled) return true;
    const auto now = std::chrono::steady_clock::now();
    if (now < pac_last_proxy_retry_at_) return false;
    const std::string host = host_of(resolved.url);
    const int port = port_of(resolved.url);
    if (host.empty() || port <= 0) return true;
    const auto result = current_tcp_probe()(host, port, cfg_.proxy_probe_timeout_ms);
    if (result.reason == TcpProbeReason::Ok) return true;
    // 脚本取不到、上次的代理也连不上:离开了那个网络,或刚唤醒网络还没通。这段时间
    // 直连;记忆留着,也不置进程级回退 —— 网络恢复后下一次探测通过就接着用,不用等
    // 用户 /proxy refresh。
    pac_last_proxy_retry_at_ = now + kPacLastProxyRetryAfter;
    LOG_INFO("[proxy] last known PAC proxy " + redact_credentials(resolved.url) +
             " unreachable (" + tcp_probe_reason_name(result.reason) + "); using direct for " +
             std::to_string(kPacLastProxyRetryAfter.count()) + " seconds");
    return false;
}

void ProxyResolver::clear_fallback_unlocked() {
    fallback_active_ = false;
    fallback_original_url_.clear();
    fallback_original_source_.clear();
    fallback_reason_.clear();
}

void ProxyResolver::adopt_system_proxy_change_unlocked() {
    if (cfg_.proxy_mode != "auto" || session_override_ != SessionOverride::None) return;
    if (!system_proxy_changed()) return;
    // 还没探测过:接下来的探测本来就会读到新设置。
    if (!auto_cache_valid_) return;
    auto_cache_valid_ = false;
    clear_fallback_unlocked();
    clear_pac_state_unlocked();
    LOG_INFO("[proxy] system proxy settings changed; detecting again");
}

bool ProxyResolver::probe_resolved_and_maybe_fallback_unlocked(const ResolvedProxy& resolved) {
    if (!cfg_.proxy_probe_enabled || resolved.url.empty()) return false;

    std::string host = host_of(resolved.url);
    int port = port_of(resolved.url);
    if (host.empty() || port <= 0) return false;

    auto probe = current_tcp_probe();
    auto result = probe(host, port, cfg_.proxy_probe_timeout_ms);
    if (result.reason == TcpProbeReason::Ok) return false;

    fallback_active_ = true;
    fallback_original_url_ = redact_credentials(resolved.url);
    fallback_original_source_ = resolved.source;
    fallback_reason_ = tcp_probe_reason_name(result.reason);
    LOG_WARN(std::string("[proxy] fallback to direct: ") + fallback_original_url_ +
             " unreachable (" + fallback_reason_ +
             (result.detail.empty() ? "" : ": " + result.detail) + ")");
    return true;
}

bool ProxyResolver::probe_and_maybe_fallback_unlocked() {
    if (!cfg_.proxy_probe_enabled) return false;

    bool needs_pac = false;
    const ResolvedProxy resolved =
        effective_unlocked("https://example.com", /*honor_fallback=*/false, &needs_pac);
    // PAC 结果因网址而异,启动时不知道该探哪个;每次使用前的探测照常作用在
    // PAC 返回的代理上。
    if (needs_pac) return false;
    return probe_resolved_and_maybe_fallback_unlocked(resolved);
}

void ProxyResolver::probe_and_maybe_fallback() {
    std::lock_guard<std::mutex> lk(mu_);
    probe_and_maybe_fallback_unlocked();
}

bool ProxyResolver::is_fallback_active() const {
    std::lock_guard<std::mutex> lk(mu_);
    return fallback_active_;
}

ProxyResolver::FallbackInfo ProxyResolver::fallback_info_snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    FallbackInfo info;
    info.active = fallback_active_;
    info.original_url = fallback_original_url_;
    info.original_source = fallback_original_source_;
    info.reason = fallback_reason_;
    return info;
}

void ProxyResolver::set_session_override_off() {
    std::lock_guard<std::mutex> lk(mu_);
    session_override_ = SessionOverride::ForceOff;
    session_override_url_.clear();
    clear_fallback_unlocked();
}

void ProxyResolver::set_session_override_url(std::string url) {
    std::lock_guard<std::mutex> lk(mu_);
    session_override_ = SessionOverride::ForceManual;
    session_override_url_ = std::move(url);
    clear_fallback_unlocked();
}

void ProxyResolver::reset_session_override() {
    std::lock_guard<std::mutex> lk(mu_);
    session_override_ = SessionOverride::None;
    session_override_url_.clear();
}

NetworkConfig ProxyResolver::config_snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    return cfg_;
}

ResolvedProxy ProxyResolver::resolve_auto_unlocked(const std::string& target_url) const {
    // auto_detect 是 platform-specific 实现;mu_ 必须已经 lock。
    // 这里不缓存 target_url,因为 host_of(target_url) 已被剥离 + 之后做 NO_PROXY 过滤,
    // detect 自身只看 scheme(有些平台代理是 per-scheme 的)。
    AutoDetectFn override_fn;
    {
        std::lock_guard<std::mutex> lk(system_pac_fn_mu());
        override_fn = auto_detect_override();
    }
    return override_fn ? override_fn(cfg_, target_url) : auto_detect(cfg_, target_url);
}

ResolvedProxy ProxyResolver::effective_unlocked(const std::string& target_url,
                                                bool honor_fallback,
                                                bool* needs_pac) const {
    const auto target_host = host_of(target_url);
    if (is_direct_local_host(target_host)) return {"", "local-direct"};
    // 系统代理设置变了要先处理:它会清掉下面第 2 步的回退状态。与探测缓存一样,
    // 逻辑上是 const,物理上改的是 mutex 保护的缓存。
    const_cast<ProxyResolver*>(this)->adopt_system_proxy_change_unlocked();
    // 1. session override 最优先(/proxy off / /proxy set)
    if (session_override_ == SessionOverride::ForceOff) {
        return {"", "session-override:off"};
    }

    // 2. fallback 短路 — 使用前探测或启动探测发现代理不可达时,所有代理来源
    //    都直连。/proxy set 会清掉旧 fallback,下一次使用时重新探测新 URL。
    if (honor_fallback && fallback_active_) {
        return {"", "auto-fallback"};
    }

    if (session_override_ == SessionOverride::ForceManual) {
        std::string norm = normalize_proxy_url(session_override_url_);
        if (norm.empty()) return {"", "none-after-error"};
        if (host_matches_no_proxy(host_of(target_url), no_proxy_list_)) {
            return {"", "no_proxy"};
        }
        return {norm, "session-override"};
    }

    // 3. config-level mode
    if (cfg_.proxy_mode == "off") {
        return {"", "mode=off"};
    }

    if (cfg_.proxy_mode == "manual") {
        std::string norm = normalize_proxy_url(cfg_.proxy_url);
        if (norm.empty()) {
            LOG_WARN("[proxy] manual proxy_url unparseable: " +
                     redact_credentials(cfg_.proxy_url));
            return {"", "none-after-error"};
        }
        if (host_matches_no_proxy(host_of(target_url), no_proxy_list_)) {
            return {"", "no_proxy"};
        }
        return {norm, "manual"};
    }

    // 4. auto: 平台代理探测(带缓存)
    // 注意 auto_detect 自身可能根据 target_url scheme 选择不同子代理,这意味着
    // 严格说 cache 应该按 (target_scheme) 分桶。当前实现简化为"探测一次,所有
    // scheme 共用同一个结果",auto_detect 内部会再根据 scheme 微调返回值。
    if (!auto_cache_valid_) {
        // const_cast 是 mutex 保护的设计权衡:effective() 是逻辑 const,
        // 但 cache 写入是物理 mutation。
        const_cast<ProxyResolver*>(this)->auto_cache_ = resolve_auto_unlocked(target_url);
        const_cast<ProxyResolver*>(this)->auto_cache_valid_ = true;
    }
    if (host_matches_no_proxy(target_host, no_proxy_list_)) {
        return {"", "no_proxy"};
    }
    // 系统用 PAC / 自动检测:结果因网址而异,交给调用方放锁后求值。
    if (auto_cache_.uses_pac()) {
        if (!needs_pac) return {"", "pac"};
        *needs_pac = true;
        return auto_cache_;
    }
    if (host_matches_no_proxy(target_host, auto_cache_.bypass)) {
        return {"", "no_proxy"};
    }
    return auto_cache_;
}

ResolvedProxy ProxyResolver::resolve_pac_outside_lock(const ResolvedProxy& system,
                                                      const std::string& target_url) const {
    const std::string key = pac_failure_key(system);
    const auto remembered_failure = [this, &key] {
        std::lock_guard<std::mutex> lk(mu_);
        return pac_failure_key_ == key &&
               std::chrono::steady_clock::now() < pac_failure_until_;
    };
    if (remembered_failure()) return pac_failure_fallback(system, target_url);

    std::optional<ResolvedProxy> evaluated;
    {
        std::lock_guard<std::mutex> pac_lock(pac_mu_);
        // 排队期间前一个请求可能刚记下失败,不再重复等超时。
        if (remembered_failure()) return pac_failure_fallback(system, target_url);
        evaluated = current_system_pac()(system.pac_auto_detect, system.pac_url, target_url);
    }
    if (evaluated) {
        evaluated->pac_auto_detect = false;
        evaluated->pac_url.clear();
        if (evaluated->source.empty()) evaluated->source = "windows-pac";
        std::lock_guard<std::mutex> lk(mu_);
        pac_failure_streak_ = 0;
        remember_pac_result_unlocked(key, target_url, *evaluated);
        return *evaluated;
    }
    std::chrono::seconds retry_after = kPacFailureRetryAfter;
    bool has_last_known = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        ++pac_failure_streak_;
        has_last_known = pac_memory_key_ == key && !pac_last_proxy_.url.empty();
        retry_after = pac_failure_retry_after(!system.pac_url.empty(),
                                              !system.url.empty() || has_last_known,
                                              pac_failure_streak_);
        pac_failure_key_ = key;
        pac_failure_until_ = std::chrono::steady_clock::now() + retry_after;
    }
    // 只记结论,不记目标网址。「上次结论」因主机而异(脚本说过直连的继续直连)。
    std::string using_what = "direct";
    if (!system.url.empty()) {
        using_what = redact_credentials(system.url);
    } else if (has_last_known) {
        using_what = "the last known results";
    }
    LOG_INFO("[proxy] PAC unavailable; using " + using_what + " for " +
             std::to_string(retry_after.count()) + " seconds");
    return pac_failure_fallback(system, target_url);
}

ResolvedProxy ProxyResolver::effective(const std::string& target_url, bool evaluate_pac) const {
    bool needs_pac = false;
    ResolvedProxy resolved;
    {
        std::lock_guard<std::mutex> lk(mu_);
        resolved = effective_unlocked(target_url, /*honor_fallback=*/true,
                                      evaluate_pac ? &needs_pac : nullptr);
    }
    if (!needs_pac) return resolved;
    return resolve_pac_outside_lock(resolved, target_url);
}

ResolvedProxy ProxyResolver::effective_for_use(const std::string& target_url) {
    bool needs_pac = false;
    ResolvedProxy resolved;
    {
        std::lock_guard<std::mutex> lk(mu_);
        resolved = effective_unlocked(target_url, /*honor_fallback=*/true, &needs_pac);
        if (!needs_pac) {
            if (resolved.url.empty()) return resolved;
            if (probe_resolved_and_maybe_fallback_unlocked(resolved)) {
                return {"", "auto-fallback"};
            }
            return resolved;
        }
    }
    // PAC 求值可能要下载脚本(数秒),期间不占 mu_,其它请求照常解析。
    resolved = resolve_pac_outside_lock(resolved, target_url);
    if (resolved.url.empty()) return resolved;
    std::lock_guard<std::mutex> lk(mu_);
    if (fallback_active_) return {"", "auto-fallback"};
    if (resolved.source == kPacLastKnownSource) {
        if (!remembered_pac_proxy_usable_unlocked(resolved)) return {"", "none"};
        return resolved;
    }
    if (probe_resolved_and_maybe_fallback_unlocked(resolved)) {
        return {"", "auto-fallback"};
    }
    return resolved;
}

ProxyOptions ProxyResolver::options_for(const std::string& target_url) const {
    ProxyOptions opts;
    opts.resolved = const_cast<ProxyResolver*>(this)->effective_for_use(target_url);

    if (opts.resolved.url.empty()) {
        return opts;
    }

    // 给 cpr 同时挂上 http 和 https,libcurl 自己根据目标 scheme 选。
    std::string norm = opts.resolved.url;
    opts.proxies = cpr::Proxies{
        {"http", norm},
        {"https", norm},
    };

    auto [user, pass] = userinfo_of(norm);
    if (!user.empty()) {
        opts.auth = cpr::ProxyAuthentication{
            {"http", cpr::EncodedAuthentication{user, pass}},
            {"https", cpr::EncodedAuthentication{user, pass}},
        };
    }

    return opts;
}

ProxyResolver& proxy_resolver() {
    static ProxyResolver inst;
    return inst;
}

cpr::SslOptions build_ssl_options(const ProxyOptions& opts) {
    (void)opts;
    // 出站 HTTPS 不校验服务器证书,也不核对主机名(openspec permissive-outbound-tls)。
    // 公司网关重签证书、内网站点用自签名或私有 CA 时,macOS / Linux 版内置的 OpenSSL
    // 不认系统里已经信任的根证书,每个请求都失败在 "unable to get local issuer
    // certificate";这里与内嵌浏览器同一口径:一律放行,没有开关。
    return cpr::Ssl(cpr::ssl::VerifyPeer{false}, cpr::ssl::VerifyHost{false},
                    cpr::ssl::NoRevoke{true});
}

std::string parse_winhttp_proxy_string(const std::string& raw,
                                       const std::string& scheme_in) {
    std::string s = trim(raw);
    if (s.empty()) return "";
    std::string scheme = to_lower(scheme_in.empty() ? "https" : scheme_in);

    // 检测是否是 `key=value;...` 格式
    if (s.find('=') == std::string::npos && s.find(';') == std::string::npos) {
        // 简单 host:port,所有 scheme 共用
        return normalize_proxy_url(s);
    }

    std::string fallback; // 没有匹配 scheme 时用第一个能用的
    std::string socks;    // socks= 条目:给没有单独条目的 scheme 兜底
    std::stringstream ss(s);
    std::string entry;
    while (std::getline(ss, entry, ';')) {
        entry = trim(entry);
        if (entry.empty()) continue;
        auto eq = entry.find('=');
        if (eq == std::string::npos) {
            // 老式纯 host:port 形态 —— 当作 "都用"
            std::string n = normalize_proxy_url(entry);
            if (!n.empty() && fallback.empty()) fallback = n;
            continue;
        }
        std::string key = to_lower(trim(entry.substr(0, eq)));
        std::string val = trim(entry.substr(eq + 1));
        if (val.empty()) continue;
        if (key == "socks") {
            // 与 Chromium ProxyRules::ParseFromString 一致:socks= 不写 scheme 时
            // 是 SOCKS4,只给没有单独条目的 scheme 用。
            if (socks.empty()) {
                socks = normalize_proxy_url(val.find("://") == std::string::npos
                                                ? "socks4://" + val : val);
            }
            continue;
        }
        std::string n = normalize_proxy_url(val);
        if (n.empty()) continue;
        if (key == scheme) return n;
        if (key == "http" || key == "https") {
            if (fallback.empty()) fallback = n;
        }
    }
    return socks.empty() ? fallback : socks;
}

std::string parse_pac_proxy_list(const std::string& raw) {
    std::string token;
    const auto take = [&token]() -> std::string {
        std::string candidate = trim(token);
        token.clear();
        return candidate.empty() ? std::string{} : normalize_proxy_url(candidate);
    };
    for (char c : raw) {
        if (c == ';' || std::isspace(static_cast<unsigned char>(c))) {
            if (auto url = take(); !url.empty()) return url;
        } else {
            token.push_back(c);
        }
    }
    return take();
}

} // namespace acecode::network
