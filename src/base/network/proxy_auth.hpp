#pragma once

// 代理认证(HTTP 407)。openspec enterprise-system-proxy 第二部分:
//   - 凭据:Windows 存凭据管理器(CredWrite,当前用户),其它平台存数据目录下 0600
//     的 proxy-credentials.json。按代理的 host:port 区分,不进 config.json、日志或聊天。
//   - 认证方式:有保存的凭据时让 libcurl 在代理给出的方式里自选(Basic / Digest /
//     NTLM / Negotiate);没有时先用当前登录的身份应答,与浏览器对公司代理的默认
//     行为相同:Windows 用登录的域账号(NTLM / Negotiate),macOS 用系统里的 Kerberos
//     票据(只有 Negotiate;libcurl 链接系统自带的 Kerberos 库,见 ports/krb5)。
//   - 407 之后:登记「这个代理等待登录」,通知已注册的界面(daemon 推给本机页面弹窗);
//     调用方可以等用户保存凭据后重试一次。

#include "proxy_resolver.hpp"


#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace cpr {
class Session;
class Response;
} // namespace cpr

namespace acecode::network {

struct ProxyCredential {
    std::string username;
    std::string password;
};

// 代理地址 → "host:port"(host 小写,缺端口按 scheme 默认)。解析不出返回空。
std::string proxy_credential_key(const std::string& proxy_url);

// --- 凭据存储 ---
std::optional<ProxyCredential> load_proxy_credential(const std::string& key);
bool save_proxy_credential(const std::string& key, const ProxyCredential& credential,
                           std::string* error = nullptr);
bool erase_proxy_credential(const std::string& key);

// 测试注入:替换整个存储(load / save / erase),传 nullptr 恢复平台实现。
struct ProxyCredentialStore {
    std::function<std::optional<ProxyCredential>(const std::string&)> load;
    std::function<bool(const std::string&, const ProxyCredential&, std::string*)> save;
    std::function<bool(const std::string&)> erase;
};
void set_proxy_credential_store_for_testing(std::optional<ProxyCredentialStore> store);

// 平台实现(proxy_credential_store_win.cpp / _posix.cpp)。
std::optional<ProxyCredential> platform_load_proxy_credential(const std::string& key);
bool platform_save_proxy_credential(const std::string& key, const ProxyCredential& credential,
                                    std::string* error);
bool platform_erase_proxy_credential(const std::string& key);

// 只给会识别 407 的请求用(网页搜索、保存时的验证):在 proxy_options_for 的基础上,
// 代理地址里没写账号时带上为这个代理保存的凭据。其它调用点继续用 proxy_options_for,
// 不带保存的凭据 —— 它们不识别 407,域密码改了之后会被反复发送、锁住账号,而且只走 Basic。
ProxyOptions proxy_options_with_sign_in(const std::string& target_url);

// CURLINFO_PROXYAUTH_AVAIL 位掩码 → "NTLM, Negotiate, Basic"(写日志与失败文本)。
std::string proxy_auth_scheme_names(long mask);

// --- 407 识别 ---
// HTTP 目标是响应码 407;HTTPS 目标是 CONNECT 被拒(libcurl 的响应码为 0,
// CURLINFO_HTTP_CONNECTCODE = 407,错误文本 "CONNECT tunnel failed, response 407")。
bool is_proxy_auth_failure(long status_code, long connect_code, const std::string& error_message);

// 这个平台能不能不问用户、直接用当前登录的身份应答代理的认证质询。
// Windows 恒为 true;macOS 取决于 libcurl 是否带 GSS-API(正常构建都带);Linux 为 false。
bool proxy_auth_uses_current_login();

// --- 给 cpr::Session 挂代理(含认证方式)---
// 设置代理、凭据、TLS 选项;有代理时设置 CURLOPT_PROXYAUTH(见文件头)。
void apply_proxy_options(cpr::Session& session, const ProxyOptions& options);

// 请求结束后调用:识别出 407 就登记并返回 true(不重复弹窗,见 report_proxy_auth_required)。
bool note_proxy_auth_result(cpr::Session& session, const ProxyOptions& options,
                            const cpr::Response& response);

// --- 等待登录 ---
struct ProxyAuthPending {
    std::string key;            // host:port
    std::string username_hint;  // 已保存但被拒的用户名(没有为空)
    bool rejected_saved = false; // true = 用了保存的凭据仍被拒
    bool delivered = false;      // 已送达至少一个界面(调用方据此决定要不要等)
    std::string offered;         // 代理在 407 里给出的认证方式,如 "NTLM, Basic"
};

// 登记 proxy_url 要求认证。同一代理已在等待时不再通知;用户在 10 分钟内取消过的
// 不再通知。通知到至少一个界面时返回 true。target_url 只取 scheme://host/ 用于
// 保存后的验证请求,不记路径与查询(搜索词在里面)。used_saved_credential 为 true
// (保存的账号被拒)时删除保存的凭据,避免错误密码被反复发送锁住域账号。
// offered / tried 只用于日志与界面说明:代理给出的认证方式、这次用了什么去应答。
bool report_proxy_auth_required(const std::string& proxy_url, const std::string& target_url,
                                bool used_saved_credential, const std::string& offered = {},
                                const std::string& tried = {});
std::optional<ProxyAuthPending> pending_proxy_auth();
// 验证请求用的地址(最近一次 407 的 scheme://host/),没有为空。
std::string proxy_auth_probe_url(const std::string& key);
// 用户保存了凭据 / 取消了弹窗。
void resolve_proxy_auth(const std::string& key);
void dismiss_proxy_auth(const std::string& key);

// 进程内 407 次数,调用方用前后差判断「这次请求里出现过 407」。
std::uint64_t proxy_auth_failure_count();
// 进程内「登录成功」次数(resolve_proxy_auth)。调用方在发请求前取基准,
// 用户在等待开始前就已登录也不会错过。
std::uint64_t proxy_auth_resolution_count();

// 等用户为 key 保存新凭据:登录次数超过 resolved_since,或存储里的凭据与 previous
// 不同即返回 true;取消、超时、abort 返回 false。按 0.5 秒轮询存储,其它进程
// (另一个工作区的 daemon)保存的也能看到。
bool wait_for_proxy_credential(const std::string& key,
                               const std::optional<ProxyCredential>& previous,
                               std::uint64_t resolved_since,
                               std::chrono::milliseconds timeout,
                               const std::atomic<bool>* abort);

// 界面通知:daemon 注册,返回「送达了几个本机页面」。没注册(TUI / headless)时
// report 返回 false,调用方不等待。
using ProxyAuthListener = std::function<int(const ProxyAuthPending&)>;
void set_proxy_auth_listener(ProxyAuthListener listener);

// 测试用:清空等待 / 取消记录与计数。
void reset_proxy_auth_state_for_testing();

} // namespace acecode::network
