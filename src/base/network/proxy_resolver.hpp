#pragma once

// 系统代理解析器(openspec/changes/respect-system-proxy)。
//
// 职责:把 NetworkConfig + 平台代理来源(Windows: WinHTTP/注册表/env;
// POSIX: env)折叠成 cpr::Proxies / cpr::ProxyAuthentication / SslOptions,
// 让所有 cpr 调用站点统一继承当前代理策略。证书信任策略不在这里配置。
//
// 调用约定:
//   network::proxy_resolver().init(cfg.network)   // 启动一次
//   auto opts = network::proxy_options_for(url);  // 每次请求
//   cpr::Post(cpr::Url{url}, opts.proxies, opts.auth, build_ssl_options(opts), ...)

#include "config/config.hpp"

#include <cpr/cprtypes.h>
#include <cpr/proxies.h>
#include <cpr/proxyauth.h>
#include <cpr/ssl_options.h>

#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace acecode::network {

// 一次解析的结果。url 为空 = 直连。source 描述来源(用于 /proxy 命令显示):
//   "windows-system" / "windows-registry" / "windows-pac" / "env:HTTPS_PROXY" /
//   "manual" / "mode=off" / "session-override" / "none" / "none-after-error"
struct ResolvedProxy {
    std::string url;
    std::string source;
    std::vector<std::string> bypass;
    // Windows「自动检测设置」/「使用设置脚本」(openspec enterprise-system-proxy)。
    // 只出现在 auto_detect() 的结果里:任一项有值时实际代理按目标网址求值,
    // url / source / bypass 是求值失败后退回的系统手填代理(→ 注册表 → 环境变量)。
    bool pac_auto_detect = false;
    std::string pac_url;
    bool uses_pac() const { return pac_auto_detect || !pac_url.empty(); }
};

// cpr 一次性 API 不接受动态参数包,所以打包成结构让调用点 splat。
struct ProxyOptions {
    cpr::Proxies proxies;             // 空 = 直连
    cpr::ProxyAuthentication auth;    // 空 = 无 user:pass
    ResolvedProxy resolved;            // 调试用:实际生效的代理
    // auth 来自登录弹窗保存的凭据。只有 proxy_options_with_sign_in(proxy_auth.hpp)
    // 会填,options_for 不带:其它调用点不识别 407,带上会让错误密码被反复发送。
    bool stored_credential = false;
};

// 凭据脱敏:`http://user:pass@host` → `http://user:***@host`。
// 用于横幅 / 日志 / `/proxy` 输出。空 / 不可解析 → 原样返回。
std::string redact_credentials(const std::string& url);

// 规范化代理 URL:补 `http://` scheme;失败返回空字符串。
// 不接受空白 / 含空格 / 不可解析的 host:port。
std::string normalize_proxy_url(const std::string& raw);

// 把逗号分隔的 NO_PROXY 字符串切成 trim 过的非空 token 列表。
std::vector<std::string> parse_no_proxy(const std::string& csv);

// 对 host(目标主机名,不带 scheme/port)做 NO_PROXY 匹配。规则:
//   - 完全匹配:`foo.com`  匹配 `foo.com`
//   - 后缀匹配:`.foo.com` 匹配 `bar.foo.com`(不匹配 `foo.com` 自身)
//   - 裸名后缀:`foo.com`  也匹配 `bar.foo.com`(libcurl 行为)
//   - 通配符  :`*` 单独存在 = 全部 host 都绕过代理
bool host_matches_no_proxy(const std::string& host,
                           const std::vector<std::string>& list);
bool is_direct_local_host(const std::string& host);

class ProxyResolver {
public:
    ProxyResolver() = default;

    // 启动时调一次。线程安全(整个生命周期内 NetworkConfig 视为不可变)。
    void init(const NetworkConfig& cfg);

    // 重新探测 auto 模式下的系统代理。manual / off 模式下是 no-op。
    // 同时清除 fallback flag 并重跑 TCP probe(refresh 语义 = 重判一切)。
    // PAC 失败缓存与已下载的脚本一并丢弃。
    void refresh();

    // 运行期换配置(设置页保存、其它 daemon 改了 config.json)。与当前配置相同
    // 时什么都不做;否则清缓存、回退状态与 PAC 状态,保留会话级 override。
    void reconfigure(const NetworkConfig& cfg);

    // openspec/changes/proxy-fallback-on-unreachable:启动后立即调一次,
    // 失败时设置 fallback flag,后续 effective() 强制返回 {"", "auto-fallback"}。
    // probe_enabled=false / 直连 / 解析不出 host 时 no-op。线程安全。
    void probe_and_maybe_fallback();

    // /proxy 命令显示用 — fallback 状态快照(若激活)。
    struct FallbackInfo {
        bool active = false;
        std::string original_url;     // 已脱敏的原代理 URL
        std::string original_source;  // 比如 "windows-system" / "manual"
        std::string reason;           // tcp_probe_reason_name(...) 输出
    };
    FallbackInfo fallback_info_snapshot() const;
    bool is_fallback_active() const;

    // 解析当前生效代理。target_url 用于:(a) 选择 http/https 子代理、
    // (b) 跑 NO_PROXY 匹配。空 URL 视作 https。
    // evaluate_pac=false 时遇到系统 PAC 不求值,返回 {"", "pac"}(启动横幅用,
    // 不让脚本下载拖慢启动)。
    ResolvedProxy effective(const std::string& target_url, bool evaluate_pac = true) const;

    // 把 effective() 翻译为 cpr 参数。failed normalization 等错误已在
    // effective() 阶段处理完,此函数不会 throw。
    ProxyOptions options_for(const std::string& target_url) const;

    // 会话级 override —— 不持久化,进程退出即丢。
    // /proxy off / /proxy set <url> / /proxy reset 各对应一个。
    void set_session_override_off();
    void set_session_override_url(std::string url);
    void reset_session_override();

    // 调试 / `/proxy` 命令使用的快照。
    NetworkConfig config_snapshot() const;

private:
    enum class SessionOverride { None, ForceOff, ForceManual };

    mutable std::mutex mu_;
    // PAC 求值串行化(第一个请求顺带下载脚本,其余排队等它)。只在 mu_ 之外持有;
    // 持有它时可以短暂拿 mu_,反过来不行。
    mutable std::mutex pac_mu_;
    NetworkConfig cfg_;
    // auto 模式下缓存的系统代理探测结果。manual / off 不写这个字段。
    ResolvedProxy auto_cache_;
    bool auto_cache_valid_ = false;

    SessionOverride session_override_ = SessionOverride::None;
    std::string session_override_url_;
    std::vector<std::string> no_proxy_list_;

    // openspec/changes/proxy-fallback-on-unreachable:进程级 fallback 状态。
    // probe_and_maybe_fallback() 写,effective() 在 session override 之后读;
    // refresh() 清空。
    bool fallback_active_ = false;
    std::string fallback_original_url_;     // 已脱敏
    std::string fallback_original_source_;
    std::string fallback_reason_;

    // PAC 求值失败的记忆:同一组 (自动检测, 脚本地址) 在 until 之前直接退回手填代理,
    // 不再让每个请求都等脚本服务器超时。refresh / reconfigure / init 清空。
    mutable std::string pac_failure_key_;
    mutable std::chrono::steady_clock::time_point pac_failure_until_{};

    void rebuild_no_proxy_list_unlocked();
    void clear_pac_state_unlocked();
    ResolvedProxy resolve_auto_unlocked(const std::string& target_url) const;
    // needs_pac 非空且系统代理要按网址求值 PAC 时,置 true 并返回 auto_detect()
    // 的原始结果(带 pac 字段),由调用方放锁后交给 resolve_pac_outside_lock。
    // needs_pac 为空时(启动探测)遇到 PAC 按「不确定」返回 {"", "pac"}。
    ResolvedProxy effective_unlocked(const std::string& target_url,
                                     bool honor_fallback,
                                     bool* needs_pac = nullptr) const;
    // 不持有 mu_ 时调用。求值成功返回 PAC 结果(url 为空 = DIRECT);失败或仍在
    // 失败记忆期内返回 system 里的手填代理。
    ResolvedProxy resolve_pac_outside_lock(const ResolvedProxy& system,
                                           const std::string& target_url) const;
    ResolvedProxy effective_for_use(const std::string& target_url);
    bool probe_resolved_and_maybe_fallback_unlocked(const ResolvedProxy& resolved);
    void clear_fallback_unlocked();
    // 持有 mu_ 时调用 — 内部探测后写 fallback 字段。返回 true = fallback 激活。
    bool probe_and_maybe_fallback_unlocked();
};

// PAC 求值失败后多久内不再重试(openspec enterprise-system-proxy)。
inline constexpr std::chrono::minutes kPacFailureRetryAfter{5};

// 进程级单例。Meyers singleton + 内部 mutex,跨线程安全。
ProxyResolver& proxy_resolver();

// 调用方便函数:`auto opts = network::proxy_options_for(url);`
inline ProxyOptions proxy_options_for(const std::string& url) {
    return proxy_resolver().options_for(url);
}

// 把 ProxyOptions 翻译成 cpr::SslOptions。保留既有 NoRevoke{true};
// ACECode 不暴露 TLS 校验绕过或 CA 注入配置。
cpr::SslOptions build_ssl_options(const ProxyOptions& opts);

// --- 仅为 Windows 平台暴露,Linux/macOS 上看不见也用不到 ---
// 解析 `ProxyServer` 的 WinHTTP/IE 字符串格式:
//   `host:port`                    → http+https 都用同一个
//   `http=p1:80;https=p2:443`      → 按 target scheme 匹配
//   `socks=p:1080;https=p2:443`    → 同 scheme 条目优先;没有时用 socks(与 Chromium
//                                     一致,不写 scheme 默认 socks4);再没有才退到
//                                     其它 http/https 条目(旧行为)
// scheme 入参为 `"http"` 或 `"https"`。返回空 = 不可解析 / 该 scheme 无配置。
std::string parse_winhttp_proxy_string(const std::string& raw,
                                       const std::string& scheme);

// 解析 WinHTTP PAC 求值返回的代理列表(`a:8080;b:8080`,也接受空白分隔),
// 取第一个能规范化的条目。全部不可用返回空。
std::string parse_pac_proxy_list(const std::string& raw);

// --- PAC / 自动检测求值(openspec enterprise-system-proxy)---
// nullopt = 求值失败(调用方退回手填代理);成功时 url 为空表示脚本返回 DIRECT。
// Windows 走 WinHTTP(WinHttpGetProxyForUrl);其它平台恒为 nullopt。
// 线程安全;慢(首个请求要下载脚本),调用方不要持锁调用。
std::optional<ResolvedProxy> evaluate_system_pac(bool auto_detect,
                                                 const std::string& pac_url,
                                                 const std::string& target_url);
// 丢弃已下载的脚本(Windows 换一个 WinHTTP 会话句柄),下次求值重新下载。
void reset_system_pac_state();

using SystemPacFn = std::function<std::optional<ResolvedProxy>(
    bool auto_detect, const std::string& pac_url, const std::string& target_url)>;
// 测试注入:set 后 ProxyResolver 走桩函数;传 nullptr 恢复 evaluate_system_pac。
void set_system_pac_for_testing(SystemPacFn fn);
SystemPacFn current_system_pac();

// --- 平台特定 auto 探测 ---
// posix 实现走 env;windows 实现走 winhttp → registry → env,并带上系统的
// 自动检测 / 设置脚本地址(pac 字段)。两个函数都只读全局状态(env 变量 /
// 注册表),不写,也不求值 PAC。失败 → ResolvedProxy{"", "none"}。
ResolvedProxy auto_detect(const NetworkConfig& cfg, const std::string& target_url);

// 测试注入:set 后 ProxyResolver 的 auto 模式用桩函数代替 auto_detect(伪造「系统
// 里配了 PAC / 手填代理」);传 nullptr 恢复。
using AutoDetectFn = std::function<ResolvedProxy(const NetworkConfig&, const std::string&)>;
void set_auto_detect_for_testing(AutoDetectFn fn);

} // namespace acecode::network
