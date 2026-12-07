#pragma once

// 系统代理解析器(openspec/changes/respect-system-proxy)。
//
// 职责:把 NetworkConfig + 平台代理来源(Windows: WinHTTP/注册表/env;
// macOS: env → 系统设置;Linux: env)折叠成 cpr::Proxies / cpr::ProxyAuthentication / SslOptions,
// 让所有 cpr 调用站点统一继承当前代理策略。出站 HTTPS 不校验服务器证书
// (build_ssl_options,openspec permissive-outbound-tls),没有配置项。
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
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace acecode::network {

// 一次解析的结果。url 为空 = 直连。source 描述来源(用于 /proxy 命令显示):
//   "windows-system" / "windows-registry" / "windows-pac" / "macos-system" /
//   "macos-pac" / "pac-last-known" / "env:HTTPS_PROXY" / "manual" / "mode=off" /
//   "session-override" / "none" / "none-after-error"
struct ResolvedProxy {
    std::string url;
    std::string source;
    std::vector<std::string> bypass;
    // Windows「自动检测设置」/「使用设置脚本」(openspec enterprise-system-proxy),
    // macOS「自动发现代理」/「自动代理配置」(openspec macos-system-proxy)。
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
//   - 通配符  :`*` 单独存在 = 全部 host 都绕过代理;条目里带 `*` 时按通配匹配
//               整个主机名(`*.corp.com`、`192.168.*`,系统例外列表常见写法)
//   - 网段    :`10.0.0.0/8`、`169.254/16`、`fd00::/8`,只在 host 本身是 IP 字面量
//               时匹配(见 host_matches_cidr)
//   - `<local>`:不带点的主机名
bool host_matches_no_proxy(const std::string& host,
                           const std::vector<std::string>& list);
bool is_direct_local_host(const std::string& host);
// host 是 IP 字面量且落在 cidr(`地址/前缀长度`)内。IPv4 的地址部分可以省略后面的
// 段(`169.254/16` = `169.254.0.0/16`)。不做 DNS 解析;写法不合法返回 false。
bool host_matches_cidr(const std::string& host, const std::string& cidr);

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

    // PAC 求值失败的记忆:同一组 (自动检测, 脚本地址) 在 until 之前直接走失败后的去向,
    // 不再让每个请求都等脚本服务器超时。refresh / reconfigure / init 清空。
    mutable std::string pac_failure_key_;
    mutable std::chrono::steady_clock::time_point pac_failure_until_{};
    // 连续失败的次数,求值成功或清状态时归零(决定头一次失败后多久重试)。
    mutable int pac_failure_streak_ = 0;

    // PAC 求值成功过的结论(openspec pac-last-known-result)。同一组 (自动检测, 脚本地址)
    // 下按「协议|主机」记最近一次的结果(url 为空 = 脚本说直连),另记最近一次给出的
    // 代理。求值失败、系统里又没有手填代理可退时用它们,不再一律改直连:只配了脚本的
    // 内网里直连连公网域名都解析不了。
    // 只在配置变化(init / reconfigure)时丢弃。系统代理变化、refresh 不清:唤醒、
    // 换 Wi-Fi 之后头一次求值最容易超时,正是要用它的时候。
    mutable std::string pac_memory_key_;
    mutable std::map<std::string, ResolvedProxy> pac_known_results_;
    mutable ResolvedProxy pac_last_proxy_;
    // 记住的代理探测不通时,在这个时间点之前直连、不再探测(kPacLastProxyRetryAfter)。
    mutable std::chrono::steady_clock::time_point pac_last_proxy_retry_at_{};

    void rebuild_no_proxy_list_unlocked();
    void clear_pac_state_unlocked();
    void forget_pac_results_unlocked() const;
    void remember_pac_result_unlocked(const std::string& key, const std::string& target_url,
                                      const ResolvedProxy& result) const;
    // 不持有 mu_ 时调用。PAC 求值失败(或仍在失败记忆期内)时这个网址的去向:
    // 系统手填代理 → 这个主机上次的结论 → 直连连不上时用最近一次的代理 → 直连。
    ResolvedProxy pac_failure_fallback(const ResolvedProxy& system,
                                       const std::string& target_url) const;
    // 持有 mu_ 时调用。记住的代理连不上(换了网络、刚唤醒网络还没通)返回 false,
    // 调用方这次直连;记忆留着,也不触发进程级回退,过一会儿重新探测。
    bool remembered_pac_proxy_usable_unlocked(const ResolvedProxy& resolved);
    // auto 模式下系统代理设置变了:丢掉探测缓存、回退状态与 PAC 失败记忆,
    // 这次解析就按新设置来。会话级 override 生效期间不处理(留到 override 解除)。
    void adopt_system_proxy_change_unlocked();
    ResolvedProxy resolve_auto_unlocked(const std::string& target_url) const;
    // needs_pac 非空且系统代理要按网址求值 PAC 时,置 true 并返回 auto_detect()
    // 的原始结果(带 pac 字段),由调用方放锁后交给 resolve_pac_outside_lock。
    // needs_pac 为空时(启动探测)遇到 PAC 按「不确定」返回 {"", "pac"}。
    ResolvedProxy effective_unlocked(const std::string& target_url,
                                     bool honor_fallback,
                                     bool* needs_pac = nullptr) const;
    // 不持有 mu_ 时调用。求值成功返回 PAC 结果(url 为空 = DIRECT);失败或仍在
    // 失败记忆期内返回 pac_failure_fallback 的结果。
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
// 例外:系统里写了脚本地址、头一次失败、又没有任何可退的代理时,只等这么久就再试
// 一次。这时只能直连,而写了脚本地址的网络里直连多半不通,不值得锁 5 分钟;再失败
// 才按 5 分钟算(笔记本带回家后脚本服务器一直不在,不能每分钟都等一次超时)。
inline constexpr std::chrono::seconds kPacFirstFailureRetryAfter{30};
// 来源标记:结果不是这次求值得到的,而是 PAC 失败时沿用的上次结论。
inline constexpr char kPacLastKnownSource[] = "pac-last-known";
// PAC 失败时沿用的代理探测不通后,多久之内直接直连、不再探测。
inline constexpr std::chrono::seconds kPacLastProxyRetryAfter{60};
// 这次求值失败之后多久再试(纯判定)。has_script_url = 系统里写了脚本地址(不是只开
// 自动发现);has_fallback_proxy = 有系统手填代理或上次求值给出的代理可退;
// failure_streak = 含这次在内的连续失败次数。
std::chrono::seconds pac_failure_retry_after(bool has_script_url, bool has_fallback_proxy,
                                             int failure_streak);

// 进程级单例。Meyers singleton + 内部 mutex,跨线程安全。
ProxyResolver& proxy_resolver();

// 调用方便函数:`auto opts = network::proxy_options_for(url);`
inline ProxyOptions proxy_options_for(const std::string& url) {
    return proxy_resolver().options_for(url);
}

// 所有 cpr 调用点共用的 TLS 选项:不校验服务器证书、不核对主机名、不查吊销
// (openspec permissive-outbound-tls)。公司网关重签的证书、内网自签名证书都放行,
// 没有配置项。自己拼 curl 句柄的调用点(websocket_client)要保持同一口径。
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
// Windows 走 WinHTTP(WinHttpGetProxyForUrl),macOS 走 CFNetwork
// (CFNetworkExecuteProxyAutoConfigurationURL);Linux 恒为 nullopt。
// 慢(首个请求要下载脚本),调用方不要持锁调用。macOS 版在调用线程上跑一个私有
// 模式的 run loop,同一时刻只能有一个求值(ProxyResolver 用 pac_mu_ 保证)。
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
// linux 实现走 env;windows 实现走 winhttp → registry → env,并带上系统的
// 自动检测 / 设置脚本地址(pac 字段);macos 实现走 env → 系统设置 > 网络 > 代理
// (同样带 pac 字段)。都只读全局状态,不写,也不求值 PAC。
// 失败 → ResolvedProxy{"", "none"}。
ResolvedProxy auto_detect(const NetworkConfig& cfg, const std::string& target_url);

// 按目标 scheme 读代理环境变量(HTTPS_PROXY / HTTP_PROXY / ALL_PROXY 及小写形式),
// 返回第一个能规范化的,来源是 "env:<变量名>"。都没有 → nullopt。
std::optional<ResolvedProxy> proxy_from_environment(const std::string& target_scheme);

// 系统代理设置自上次 auto_detect() 以来是否变过;读取即清除。macOS 靠系统通知
// 得知(用户开关代理软件的「系统代理」、换网络),其它平台恒为 false。
// ProxyResolver 持锁调用,实现必须很快。
bool consume_system_proxy_change();

// 测试注入:set 后 ProxyResolver 用桩函数代替 consume_system_proxy_change;传
// nullptr 恢复。
using SystemProxyChangeFn = std::function<bool()>;
void set_system_proxy_change_for_testing(SystemProxyChangeFn fn);

// 测试注入:set 后 ProxyResolver 的 auto 模式用桩函数代替 auto_detect(伪造「系统
// 里配了 PAC / 手填代理」);传 nullptr 恢复。
using AutoDetectFn = std::function<ResolvedProxy(const NetworkConfig&, const std::string&)>;
void set_auto_detect_for_testing(AutoDetectFn fn);

} // namespace acecode::network
