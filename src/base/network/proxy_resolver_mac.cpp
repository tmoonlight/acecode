// macOS 的 auto_detect 实现(openspec macos-system-proxy):
//   1) 环境变量(终端里显式设的优先,与接入系统设置之前的行为一致)
//   2) 系统设置 > 网络 > 代理:手填的 HTTP / HTTPS / SOCKS 代理与例外列表
// 系统里的「自动代理配置」/「自动发现代理」记进结果的 pac 字段,由 evaluate_system_pac
// 按目标网址交给 CFNetwork 求值;手填代理是求值失败后的退回值。
//
// 读设置、监听变化的做法与 Chromium 相同(proxy_config_service_mac.cc:
// SCDynamicStoreCopyProxies + SCDynamicStoreKeyCreateProxies 通知)。PAC 求值走
// 系统求值器,几个已知的坑也照 Chromium 的处理(proxy_resolver_apple_request.cc),
// 见 run_pac 的注释。libcurl 自己不读 macOS 的系统代理。
//
// 「设置 → 用哪个代理」的判断在 mac_proxy_settings.cpp(纯函数,各平台都有单测);
// 本文件只做系统接口的读取与转换。

#if defined(__APPLE__)

#include "mac_proxy_settings.hpp"
#include "proxy_resolver.hpp"
#include "utils/logger.hpp"

#include <CFNetwork/CFNetwork.h>
#include <CoreFoundation/CoreFoundation.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <dispatch/dispatch.h>

#include <atomic>
#include <cctype>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace acecode::network {

namespace {

// PAC 求值(含下载脚本)最多等这么久。系统求值器自己没有超时;Windows 那边下载
// 脚本的上限也是 8 秒(连接 3 秒 + 接收 5 秒)。超时算失败,5 分钟内不再尝试。
constexpr CFTimeInterval kPacTimeoutSeconds = 8.0;

// 持有一个 +1 引用,离开作用域释放。
template <typename T>
class CfRef {
public:
    CfRef() = default;
    explicit CfRef(T ref) : ref_(ref) {}
    CfRef(const CfRef&) = delete;
    CfRef& operator=(const CfRef&) = delete;
    CfRef(CfRef&& other) noexcept : ref_(other.ref_) { other.ref_ = nullptr; }
    CfRef& operator=(CfRef&& other) noexcept {
        if (this != &other) {
            reset();
            ref_ = other.ref_;
            other.ref_ = nullptr;
        }
        return *this;
    }
    ~CfRef() { reset(); }

    T get() const { return ref_; }
    explicit operator bool() const { return ref_ != nullptr; }

private:
    void reset() {
        if (ref_) CFRelease(ref_);
        ref_ = nullptr;
    }
    T ref_ = nullptr;
};

std::string scheme_of_url(const std::string& url) {
    auto pos = url.find("://");
    if (pos == std::string::npos) return "https";
    std::string s = url.substr(0, pos);
    for (auto& c : s) c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string cf_to_utf8(CFStringRef text) {
    if (!text) return "";
    const CFIndex capacity =
        CFStringGetMaximumSizeForEncoding(CFStringGetLength(text), kCFStringEncodingUTF8) + 1;
    std::string out(static_cast<std::size_t>(capacity), '\0');
    if (!CFStringGetCString(text, out.data(), capacity, kCFStringEncodingUTF8)) return "";
    out.resize(std::strlen(out.c_str()));
    return out;
}

CfRef<CFURLRef> url_from_utf8(const std::string& text) {
    if (text.empty()) return CfRef<CFURLRef>();
    CfRef<CFStringRef> string(CFStringCreateWithBytes(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(text.data()),
        static_cast<CFIndex>(text.size()), kCFStringEncodingUTF8, false));
    if (!string) return CfRef<CFURLRef>();
    return CfRef<CFURLRef>(CFURLCreateWithString(kCFAllocatorDefault, string.get(), nullptr));
}

// 字典取值都核对类型:键缺失或类型不对一律当没设。
int dict_int(CFDictionaryRef dict, CFStringRef key) {
    const void* value = CFDictionaryGetValue(dict, key);
    if (!value || CFGetTypeID(value) != CFNumberGetTypeID()) return 0;
    int out = 0;
    CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberIntType, &out);
    return out;
}

std::string dict_string(CFDictionaryRef dict, CFStringRef key) {
    const void* value = CFDictionaryGetValue(dict, key);
    if (!value || CFGetTypeID(value) != CFStringGetTypeID()) return "";
    return cf_to_utf8(static_cast<CFStringRef>(value));
}

MacProxySettings::Endpoint read_endpoint(CFDictionaryRef dict, CFStringRef enable_key,
                                         CFStringRef host_key, CFStringRef port_key) {
    MacProxySettings::Endpoint out;
    out.enabled = dict_int(dict, enable_key) != 0;
    out.host = dict_string(dict, host_key);
    out.port = dict_int(dict, port_key);
    return out;
}

// 读「系统设置 > 网络 > 代理」当前生效的那一份(系统已按主网络接口合并好)。
std::optional<MacProxySettings> read_system_settings() {
    CfRef<CFDictionaryRef> dict(SCDynamicStoreCopyProxies(nullptr));
    if (!dict) return std::nullopt;

    MacProxySettings out;
    out.http = read_endpoint(dict.get(), kSCPropNetProxiesHTTPEnable, kSCPropNetProxiesHTTPProxy,
                             kSCPropNetProxiesHTTPPort);
    out.https = read_endpoint(dict.get(), kSCPropNetProxiesHTTPSEnable,
                              kSCPropNetProxiesHTTPSProxy, kSCPropNetProxiesHTTPSPort);
    out.socks = read_endpoint(dict.get(), kSCPropNetProxiesSOCKSEnable,
                              kSCPropNetProxiesSOCKSProxy, kSCPropNetProxiesSOCKSPort);
    out.pac_enabled = dict_int(dict.get(), kSCPropNetProxiesProxyAutoConfigEnable) != 0;
    out.pac_url = dict_string(dict.get(), kSCPropNetProxiesProxyAutoConfigURLString);
    out.auto_discovery = dict_int(dict.get(), kSCPropNetProxiesProxyAutoDiscoveryEnable) != 0;
    out.exclude_simple_hostnames =
        dict_int(dict.get(), kSCPropNetProxiesExcludeSimpleHostnames) != 0;

    const void* list = CFDictionaryGetValue(dict.get(), kSCPropNetProxiesExceptionsList);
    if (list && CFGetTypeID(list) == CFArrayGetTypeID()) {
        const CFArrayRef array = static_cast<CFArrayRef>(list);
        const CFIndex count = CFArrayGetCount(array);
        for (CFIndex i = 0; i < count; ++i) {
            const void* item = CFArrayGetValueAtIndex(array, i);
            if (item && CFGetTypeID(item) == CFStringGetTypeID()) {
                out.exceptions.push_back(cf_to_utf8(static_cast<CFStringRef>(item)));
            }
        }
    }
    return out;
}

// --- 系统设置变化 ---
// 系统在代理设置变化时(用户改设置、代理软件开关「系统代理」、换网络)发通知,
// 这里只把一个原子量置位;ProxyResolver 下次解析时经 consume_system_proxy_change
// 读到,重新探测。回调不碰任何对象,所以进程退出时没有需要先停掉的东西。
std::atomic<bool> g_settings_changed{false};

void on_settings_changed(SCDynamicStoreRef /*store*/, CFArrayRef /*changed_keys*/,
                         void* /*info*/) {
    g_settings_changed.store(true, std::memory_order_relaxed);
}

// 整个进程只注册一次。监听句柄与队列故意不释放:它们要活到进程结束。
// 注册失败时系统设置的变化要 /proxy refresh 或重启才生效(与 Windows 相同)。
void start_settings_watch() {
    static std::once_flag once;
    std::call_once(once, [] {
        SCDynamicStoreRef store = SCDynamicStoreCreate(
            kCFAllocatorDefault, CFSTR("ACECode"), on_settings_changed, nullptr);
        CfRef<CFStringRef> key(SCDynamicStoreKeyCreateProxies(kCFAllocatorDefault));
        bool watching = false;
        if (store && key) {
            const void* keys[] = {key.get()};
            CfRef<CFArrayRef> key_list(
                CFArrayCreate(kCFAllocatorDefault, keys, 1, &kCFTypeArrayCallBacks));
            dispatch_queue_t queue =
                dispatch_queue_create("acecode.system-proxy-watch", DISPATCH_QUEUE_SERIAL);
            watching = key_list && queue &&
                       SCDynamicStoreSetNotificationKeys(store, key_list.get(), nullptr) &&
                       SCDynamicStoreSetDispatchQueue(store, queue);
        }
        if (!watching) {
            LOG_WARN("[proxy] could not watch system proxy settings; later changes need "
                     "/proxy refresh");
        }
    });
}

// --- PAC 求值 ---
struct PacCallState {
    CFArrayRef proxies = nullptr; // 回调里 retain,调用方负责释放
    bool done = false;
    bool failed = false;
};

void on_pac_result(void* client, CFArrayRef proxies, CFErrorRef error) {
    auto* state = static_cast<PacCallState*>(client);
    // 代理数组和错误二者必居其一。
    if (error || !proxies) {
        state->failed = true;
    } else {
        state->proxies = static_cast<CFArrayRef>(CFRetain(proxies));
    }
    state->done = true;
    CFRunLoopStop(CFRunLoopGetCurrent());
}

std::vector<MacProxyEntry> entries_from_array(CFArrayRef array) {
    std::vector<MacProxyEntry> out;
    if (!array) return out;
    const CFIndex count = CFArrayGetCount(array);
    for (CFIndex i = 0; i < count; ++i) {
        const void* item = CFArrayGetValueAtIndex(array, i);
        if (!item || CFGetTypeID(item) != CFDictionaryGetTypeID()) continue;
        const CFDictionaryRef dict = static_cast<CFDictionaryRef>(item);
        MacProxyEntry entry;
        const void* type = CFDictionaryGetValue(dict, kCFProxyTypeKey);
        if (type && CFGetTypeID(type) == CFStringGetTypeID()) {
            const CFStringRef name = static_cast<CFStringRef>(type);
            if (CFEqual(name, kCFProxyTypeNone)) {
                entry.kind = MacProxyEntry::Kind::Direct;
            } else if (CFEqual(name, kCFProxyTypeHTTP) || CFEqual(name, kCFProxyTypeHTTPS)) {
                // 这里的 HTTPS 指「给 https 网址用的代理」,代理本身仍是 HTTP 代理。
                entry.kind = MacProxyEntry::Kind::Http;
            } else if (CFEqual(name, kCFProxyTypeSOCKS)) {
                entry.kind = MacProxyEntry::Kind::Socks;
            }
        }
        entry.host = dict_string(dict, kCFProxyHostNameKey);
        entry.port = dict_int(dict, kCFProxyPortNumberKey);
        out.push_back(std::move(entry));
    }
    return out;
}

// 让系统下载并执行 script,返回它给 target 的代理列表。nullopt = 超时或出错。
//
// 在调用线程上用一个私有模式跑 run loop,直到回调到达或超时。调用方保证同一
// 时刻只有一个求值在跑(ProxyResolver 的 pac_mu_)。
std::optional<std::vector<MacProxyEntry>> run_pac(CFURLRef script, CFURLRef target) {
    // CFNetwork 的内部状态要先用一次普通查询初始化,否则 PAC 求值可能一直不回调
    // (Chromium 记的 rdar://5530166,每次求值前都调)。
    {
        CfRef<CFDictionaryRef> empty(CFDictionaryCreate(kCFAllocatorDefault, nullptr, nullptr, 0,
                                                        &kCFTypeDictionaryKeyCallBacks,
                                                        &kCFTypeDictionaryValueCallBacks));
        if (empty) {
            CfRef<CFArrayRef> warm_up(CFNetworkCopyProxiesForURL(target, empty.get()));
        }
    }

    PacCallState state;
    CFStreamClientContext context = {0, &state, nullptr, nullptr, nullptr};
    CfRef<CFRunLoopSourceRef> source(
        CFNetworkExecuteProxyAutoConfigurationURL(script, target, on_pac_result, &context));
    if (!source) {
        LOG_INFO("[proxy] PAC evaluation could not start");
        return std::nullopt;
    }

    const CFStringRef mode = CFSTR("com.acecode.proxy-pac");
    const CFRunLoopRef loop = CFRunLoopGetCurrent();
    CFRunLoopAddSource(loop, source.get(), mode);
    const CFAbsoluteTime deadline = CFAbsoluteTimeGetCurrent() + kPacTimeoutSeconds;
    while (!state.done) {
        const CFTimeInterval left = deadline - CFAbsoluteTimeGetCurrent();
        if (left <= 0) break;
        // Finished = 这个模式里已经没有可等的东西,再等也不会有回调。
        if (CFRunLoopRunInMode(mode, left, false) == kCFRunLoopRunFinished) break;
    }
    // 先让 source 失效再移除:超时之后回调不会再触发,不会碰到已经出栈的 state。
    CFRunLoopSourceInvalidate(source.get());
    CFRunLoopRemoveSource(loop, source.get(), mode);

    CfRef<CFArrayRef> proxies(state.proxies);
    // 只记结论,不记目标网址。失败会被 ProxyResolver 记住 5 分钟,这条不会刷屏。
    if (!state.done) {
        LOG_INFO("[proxy] PAC evaluation timed out");
        return std::nullopt;
    }
    if (state.failed) {
        LOG_INFO("[proxy] PAC evaluation failed (script download or script error)");
        return std::nullopt;
    }
    return entries_from_array(proxies.get());
}

// 「自动发现代理」:系统设置里没有脚本地址,问系统它为这个网址找到的脚本。
// 没找到(网络里没有 WPAD)返回空。
CfRef<CFURLRef> discovered_script_url(CFURLRef target) {
    CfRef<CFDictionaryRef> settings(CFNetworkCopySystemProxySettings());
    if (!settings) return CfRef<CFURLRef>();
    CfRef<CFArrayRef> proxies(CFNetworkCopyProxiesForURL(target, settings.get()));
    if (!proxies) return CfRef<CFURLRef>();
    const CFIndex count = CFArrayGetCount(proxies.get());
    for (CFIndex i = 0; i < count; ++i) {
        const void* item = CFArrayGetValueAtIndex(proxies.get(), i);
        if (!item || CFGetTypeID(item) != CFDictionaryGetTypeID()) continue;
        const CFDictionaryRef dict = static_cast<CFDictionaryRef>(item);
        const void* type = CFDictionaryGetValue(dict, kCFProxyTypeKey);
        if (!type || CFGetTypeID(type) != CFStringGetTypeID() ||
            !CFEqual(static_cast<CFStringRef>(type), kCFProxyTypeAutoConfigurationURL)) {
            continue;
        }
        const void* url = CFDictionaryGetValue(dict, kCFProxyAutoConfigurationURLKey);
        if (url && CFGetTypeID(url) == CFURLGetTypeID()) {
            return CfRef<CFURLRef>(static_cast<CFURLRef>(CFRetain(url)));
        }
    }
    return CfRef<CFURLRef>();
}

} // anonymous namespace

ResolvedProxy auto_detect(const NetworkConfig& /*cfg*/, const std::string& target_url) {
    const std::string scheme = scheme_of_url(target_url);
    if (auto env = proxy_from_environment(scheme)) return *env;

    // 先注册通知再读,读与注册之间的变化不会漏掉。
    start_settings_watch();
    const std::optional<MacProxySettings> settings = read_system_settings();
    if (!settings) {
        LOG_WARN("[proxy] could not read macOS system proxy settings");
        return {"", "none"};
    }
    ResolvedProxy out = resolve_mac_proxy_settings(*settings, scheme);
    if (out.uses_pac()) {
        LOG_INFO(std::string("[proxy] system proxy uses ") +
                 (out.pac_url.empty() ? std::string("auto discovery")
                                      : "PAC " + redact_credentials(out.pac_url)) +
                 "; fallback " +
                 (out.url.empty() ? std::string("direct") : redact_credentials(out.url)));
    } else if (!out.url.empty()) {
        LOG_INFO("[proxy] macOS system proxy: " + redact_credentials(out.url) + " (" +
                 std::to_string(out.bypass.size()) + " exceptions)");
    }
    return out;
}

std::optional<ResolvedProxy> evaluate_system_pac(bool auto_detect, const std::string& pac_url,
                                                 const std::string& target_url) {
    if (!auto_detect && pac_url.empty()) return std::nullopt;
    const CfRef<CFURLRef> target = url_from_utf8(mac_pac_query_url(target_url));
    if (!target) return std::nullopt;

    CfRef<CFURLRef> script =
        pac_url.empty() ? discovered_script_url(target.get()) : url_from_utf8(pac_url);
    if (!script) {
        LOG_INFO(pac_url.empty() ? "[proxy] auto discovery found no PAC script"
                                 : "[proxy] PAC script URL is not usable");
        return std::nullopt;
    }

    const auto entries = run_pac(script.get(), target.get());
    if (!entries) return std::nullopt;
    std::optional<ResolvedProxy> picked = pick_mac_pac_proxy(*entries);
    if (!picked) LOG_WARN("[proxy] PAC returned an unusable proxy list");
    return picked;
}

// CFNetwork 自己管脚本的下载与缓存,这里没有可以丢弃的状态。
void reset_system_pac_state() {}

bool consume_system_proxy_change() {
    return g_settings_changed.exchange(false, std::memory_order_relaxed);
}

} // namespace acecode::network

#endif // __APPLE__
