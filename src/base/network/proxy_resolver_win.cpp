// Windows 平台 auto_detect 实现。回退链(design.md Decision 1):
//   1) WinHTTP IE config (覆盖 Fiddler/Charles 注入点)
//   2) HKCU 注册表 ProxyEnable/ProxyServer
//   3) 环境变量(与 POSIX 行为对齐)
// IE config 里的「自动检测设置」/「使用设置脚本」记进结果的 pac 字段,由
// evaluate_system_pac 按目标网址交给 WinHTTP 求值(openspec enterprise-system-proxy);
// 上面三步找到的手填代理是 PAC 失败时的退回值,与 Chromium 相同。
//
// MSVC 与 MinGW 都通过 CMakeLists 链接 winhttp;此处再加一道 `#pragma` 是为了
// 让 IDE 直接打开本文件 build 时也能解析符号。

#if _WIN32

#include "proxy_resolver.hpp"
#include "utils/encoding.hpp"
#include "utils/logger.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>

#if defined(_MSC_VER)
#pragma comment(lib, "winhttp.lib")
#endif

#include <cstdlib>
#include <algorithm>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace acecode::network {

namespace {

std::string wide_to_utf8(LPCWSTR ws) {
    if (!ws) return "";
    int sz = ::WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (sz <= 0) return "";
    std::string out(static_cast<size_t>(sz), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), sz, nullptr, nullptr);
    out.resize(static_cast<size_t>(sz - 1));
    return out;
}

std::string scheme_of_url(const std::string& url) {
    auto pos = url.find("://");
    if (pos == std::string::npos) return "https";
    std::string s = url.substr(0, pos);
    for (auto& c : s) c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
    return s;
}

// WinHttpGetIEProxyConfigForCurrentUser 的结果:手填代理(可能为空)+ PAC 设置。
struct IeProxySettings {
    std::optional<ResolvedProxy> manual;
    bool auto_detect = false;
    std::string pac_url;
};

// (1) WinHTTP — IE 设置(Fiddler/Charles 修改的就是这一处)。
// 失败时返回空设置。任何 SEH/异常都吞掉避免阻塞启动。
IeProxySettings read_winhttp_ie(const std::string& target_scheme) {
    IeProxySettings out;
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG cfg = {};
    BOOL ok = FALSE;
    try {
        ok = ::WinHttpGetIEProxyConfigForCurrentUser(&cfg);
    } catch (...) {
        LOG_WARN("[proxy] WinHttpGetIEProxyConfigForCurrentUser threw; falling back");
        return out;
    }
    if (!ok) {
        DWORD err = ::GetLastError();
        // ERROR_FILE_NOT_FOUND 表示当前用户从未配置 IE 代理 —— 安静回退。
        if (err != ERROR_FILE_NOT_FOUND) {
            LOG_WARN("[proxy] WinHttpGetIEProxyConfigForCurrentUser failed: " +
                     std::to_string(err));
        }
        return out;
    }

    out.auto_detect = cfg.fAutoDetect != FALSE;
    out.pac_url = wide_to_utf8(cfg.lpszAutoConfigUrl);
    std::string raw = wide_to_utf8(cfg.lpszProxy);
    auto bypass = wide_to_utf8(cfg.lpszProxyBypass);
    if (cfg.lpszAutoConfigUrl) ::GlobalFree(cfg.lpszAutoConfigUrl);
    if (cfg.lpszProxy) ::GlobalFree(cfg.lpszProxy);
    if (cfg.lpszProxyBypass) ::GlobalFree(cfg.lpszProxyBypass);
    std::replace(bypass.begin(), bypass.end(), ';', ',');

    if (!raw.empty()) {
        std::string parsed = parse_winhttp_proxy_string(raw, target_scheme);
        if (!parsed.empty()) {
            out.manual = ResolvedProxy{parsed, "windows-system", parse_no_proxy(bypass)};
        }
    }
    return out;
}

// (2) 注册表回退。WinHTTP API 在某些精简 SKU 上不可用时仍然能拿到。
std::optional<ResolvedProxy> try_registry(const std::string& target_scheme) {
    HKEY hk = nullptr;
    LONG rc = ::RegOpenKeyExW(HKEY_CURRENT_USER,
                              L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
                              0, KEY_READ, &hk);
    if (rc != ERROR_SUCCESS) {
        LOG_WARN("[proxy] RegOpenKeyExW Internet Settings failed: " + std::to_string(rc));
        return std::nullopt;
    }

    DWORD enabled = 0;
    DWORD enabled_size = sizeof(enabled);
    rc = ::RegQueryValueExW(hk, L"ProxyEnable", nullptr, nullptr,
                            reinterpret_cast<LPBYTE>(&enabled), &enabled_size);
    if (rc != ERROR_SUCCESS || enabled == 0) {
        ::RegCloseKey(hk);
        return std::nullopt;
    }

    DWORD type = 0;
    DWORD bytes = 0;
    rc = ::RegQueryValueExW(hk, L"ProxyServer", nullptr, &type, nullptr, &bytes);
    if (rc != ERROR_SUCCESS || type != REG_SZ || bytes == 0) {
        ::RegCloseKey(hk);
        return std::nullopt;
    }
    std::wstring buf(bytes / sizeof(wchar_t), L'\0');
    rc = ::RegQueryValueExW(hk, L"ProxyServer", nullptr, nullptr,
                            reinterpret_cast<LPBYTE>(buf.data()), &bytes);
    DWORD bypass_bytes = 0;
    std::wstring bypass;
    if (::RegGetValueW(hk, nullptr, L"ProxyOverride", RRF_RT_REG_SZ, nullptr, nullptr, &bypass_bytes) == ERROR_SUCCESS && bypass_bytes <= 65536) {
        bypass.resize(bypass_bytes / sizeof(wchar_t));
        if (::RegGetValueW(hk, nullptr, L"ProxyOverride", RRF_RT_REG_SZ, nullptr, bypass.data(), &bypass_bytes) != ERROR_SUCCESS) bypass.clear();
    }
    ::RegCloseKey(hk);
    if (rc != ERROR_SUCCESS) return std::nullopt;

    while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
    std::string raw = wide_to_utf8(buf.c_str());
    std::string parsed = parse_winhttp_proxy_string(raw, target_scheme);
    if (parsed.empty()) return std::nullopt;
    auto exclusions = wide_to_utf8(bypass.c_str());
    std::replace(exclusions.begin(), exclusions.end(), ';', ',');
    return ResolvedProxy{parsed, "windows-registry", parse_no_proxy(exclusions)};
}

// (3) 环境变量。Windows 也会有用户在 cmd / PowerShell 设置 HTTPS_PROXY,与
// POSIX 行为保持一致。
std::optional<std::pair<std::string, std::string>> try_env(const std::string& target_scheme) {
    std::vector<const char*> ordered;
    if (target_scheme == "https") {
        ordered = {"HTTPS_PROXY", "https_proxy", "ALL_PROXY", "all_proxy",
                   "HTTP_PROXY", "http_proxy"};
    } else {
        ordered = {"HTTP_PROXY", "http_proxy", "ALL_PROXY", "all_proxy",
                   "HTTPS_PROXY", "https_proxy"};
    }
    for (const char* n : ordered) {
        std::string v = getenv_utf8(n);
        if (!v.empty()) {
            std::string norm = normalize_proxy_url(v);
            if (!norm.empty()) {
                return std::make_pair(norm, std::string("env:") + n);
            }
        }
    }
    return std::nullopt;
}

// PAC 求值用的 WinHTTP 会话。WinHTTP 按会话句柄缓存已下载的脚本,所以整个进程
// 共用一个;reset_system_pac_state 换新句柄让下次求值重新下载。shared_ptr 让
// 正在求值的调用持有旧句柄直到返回,换句柄时不会关掉别人手里的句柄。
using PacSession = std::shared_ptr<void>;

std::mutex& pac_session_mu() {
    static std::mutex m;
    return m;
}

PacSession& pac_session_slot() {
    static PacSession session;
    return session;
}

PacSession open_pac_session() {
    HINTERNET handle = ::WinHttpOpen(L"ACECode-ProxyResolver", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!handle) {
        LOG_WARN("[proxy] WinHttpOpen for PAC failed: " + std::to_string(::GetLastError()));
        return nullptr;
    }
    // 下载脚本的超时:解析 / 连接 / 发送 3 秒,接收 5 秒。企业脚本服务器慢时
    // 首个请求最多等这么久,失败后 5 分钟内不再尝试(ProxyResolver 记着)。
    ::WinHttpSetTimeouts(handle, 3000, 3000, 3000, 5000);
    return PacSession(handle, [](void* h) { ::WinHttpCloseHandle(static_cast<HINTERNET>(h)); });
}

PacSession current_pac_session() {
    std::lock_guard<std::mutex> lk(pac_session_mu());
    auto& slot = pac_session_slot();
    if (!slot) slot = open_pac_session();
    return slot;
}

const char* pac_error_name(DWORD err) {
    switch (err) {
        case ERROR_WINHTTP_AUTODETECTION_FAILED: return "auto-detect found no script";
        case ERROR_WINHTTP_UNABLE_TO_DOWNLOAD_SCRIPT: return "script download failed";
        case ERROR_WINHTTP_BAD_AUTO_PROXY_SCRIPT: return "script error";
        case ERROR_WINHTTP_UNRECOGNIZED_SCHEME: return "unsupported script URL";
        case ERROR_WINHTTP_INVALID_URL: return "invalid URL";
        case ERROR_WINHTTP_LOGIN_FAILURE: return "script server login failed";
        default: return "error";
    }
}

} // anonymous namespace

ResolvedProxy auto_detect(const NetworkConfig& /*cfg*/, const std::string& target_url) {
    std::string scheme = scheme_of_url(target_url);

    const IeProxySettings ie = read_winhttp_ie(scheme);
    ResolvedProxy out{"", "none"};
    if (ie.manual.has_value() && !ie.manual->url.empty()) {
        out = *ie.manual;
    } else if (auto v = try_registry(scheme); v.has_value() && !v->url.empty()) {
        out = *v;
    } else if (auto e = try_env(scheme); e.has_value()) {
        out = ResolvedProxy{e->first, e->second};
    }
    out.pac_auto_detect = ie.auto_detect;
    out.pac_url = ie.pac_url;
    if (out.uses_pac()) {
        LOG_INFO(std::string("[proxy] system proxy uses ") +
                 (ie.auto_detect ? "auto-detect" : "") +
                 (ie.auto_detect && !ie.pac_url.empty() ? " + " : "") +
                 (ie.pac_url.empty() ? "" : "setup script " + redact_credentials(ie.pac_url)) +
                 "; fallback " +
                 (out.url.empty() ? std::string("direct") : redact_credentials(out.url)));
    }
    return out;
}

std::optional<ResolvedProxy> evaluate_system_pac(bool auto_detect,
                                                 const std::string& pac_url,
                                                 const std::string& target_url) {
    if (!auto_detect && pac_url.empty()) return std::nullopt;
    const PacSession session = current_pac_session();
    if (!session) return std::nullopt;

    const std::wstring wide_target = utf8_to_wide(target_url);
    const std::wstring wide_pac = utf8_to_wide(pac_url);
    WINHTTP_AUTOPROXY_OPTIONS options = {};
    // 两个标志同时给时 WinHTTP 先自动检测,找不到再用脚本地址(MS 文档)。
    if (auto_detect) {
        options.dwFlags |= WINHTTP_AUTOPROXY_AUTO_DETECT;
        options.dwAutoDetectFlags = WINHTTP_AUTO_DETECT_TYPE_DHCP | WINHTTP_AUTO_DETECT_TYPE_DNS_A;
    }
    if (!pac_url.empty()) {
        options.dwFlags |= WINHTTP_AUTOPROXY_CONFIG_URL;
        options.lpszAutoConfigUrl = wide_pac.c_str();
    }
    // 脚本服务器要域账号认证时用当前登录身份(与 Chromium 更新器相同)。
    options.fAutoLogonIfChallenged = TRUE;

    WINHTTP_PROXY_INFO info = {};
    if (!::WinHttpGetProxyForUrl(static_cast<HINTERNET>(session.get()), wide_target.c_str(),
                                 &options, &info)) {
        const DWORD err = ::GetLastError();
        // 只记错误码,不记目标网址(搜索词在网址里)。失败会被记住 5 分钟,
        // 这条日志不会每个请求都出现。
        LOG_INFO("[proxy] PAC evaluation failed: " + std::to_string(err) + " (" +
                 pac_error_name(err) + ")");
        return std::nullopt;
    }
    const std::string list = wide_to_utf8(info.lpszProxy);
    if (info.lpszProxy) ::GlobalFree(info.lpszProxy);
    if (info.lpszProxyBypass) ::GlobalFree(info.lpszProxyBypass);

    // NO_PROXY = 脚本返回 DIRECT。注意 WinHTTP 不认 PAC 里的 SOCKS 条目,只给
    // SOCKS 的脚本也会落到这里(实测 2026-11-30),只能请用户手填 socks5://。
    if (info.dwAccessType != WINHTTP_ACCESS_TYPE_NAMED_PROXY) {
        return ResolvedProxy{"", "windows-pac"};
    }
    std::string url = parse_pac_proxy_list(list);
    if (url.empty()) {
        LOG_WARN("[proxy] PAC returned an unusable proxy list");
        return std::nullopt;
    }
    return ResolvedProxy{std::move(url), "windows-pac"};
}

void reset_system_pac_state() {
    std::lock_guard<std::mutex> lk(pac_session_mu());
    pac_session_slot().reset();
}

// Windows 不监听系统代理变化:改了系统设置要 /proxy refresh 或重启。
bool consume_system_proxy_change() { return false; }

} // namespace acecode::network

#endif // _WIN32
