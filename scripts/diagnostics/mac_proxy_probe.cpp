// macOS proxy diagnostics. Answers, on the machine it runs on:
//   1. what System Settings > Network > Proxies currently says,
//   2. which proxy the system's PAC script gives for a target URL,
//   3. whether that proxy lets a request through without sign-in, and
//   4. whether it lets a request through with the current login's Kerberos
//      ticket (Negotiate), which is what browsers do silently.
//
// It uses the same system calls as src/base/network/proxy_resolver_mac.cpp and
// the same libcurl options as src/base/network/proxy_auth.cpp, so its result is
// what ACECode would get. It only sends a HEAD request to the target.
//
// Build and run with the tools that ship with Xcode's command line tools:
//   sh scripts/diagnostics/mac_proxy_probe.sh [--target URL] [--proxy URL] [--pac URL] [--verbose]
// --verbose adds libcurl's trace of the sign-in attempt (it names the Kerberos error).

#include <CFNetwork/CFNetwork.h>
#include <CoreFoundation/CoreFoundation.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <curl/curl.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

std::string cf_to_utf8(CFStringRef text) {
    if (!text) return "";
    const CFIndex capacity =
        CFStringGetMaximumSizeForEncoding(CFStringGetLength(text), kCFStringEncodingUTF8) + 1;
    std::string out(static_cast<std::size_t>(capacity), '\0');
    if (!CFStringGetCString(text, &out[0], capacity, kCFStringEncodingUTF8)) return "";
    out.resize(std::strlen(out.c_str()));
    return out;
}

CFURLRef url_from_utf8(const std::string& text) {
    CFStringRef string = CFStringCreateWithBytes(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(text.data()),
        static_cast<CFIndex>(text.size()), kCFStringEncodingUTF8, false);
    if (!string) return nullptr;
    CFURLRef url = CFURLCreateWithString(kCFAllocatorDefault, string, nullptr);
    CFRelease(string);
    return url;
}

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

struct SystemSettings {
    bool read = false;
    bool pac_enabled = false;
    std::string pac_url;
    bool discovery = false;
    std::string http, https, socks; // "host:port" when enabled
    int exceptions = 0;
};

std::string endpoint(CFDictionaryRef dict, CFStringRef enable, CFStringRef host, CFStringRef port) {
    if (dict_int(dict, enable) == 0) return "";
    const std::string name = dict_string(dict, host);
    if (name.empty()) return "";
    return name + ":" + std::to_string(dict_int(dict, port));
}

SystemSettings read_system_settings() {
    SystemSettings out;
    CFDictionaryRef dict = SCDynamicStoreCopyProxies(nullptr);
    if (!dict) return out;
    out.read = true;
    out.pac_enabled = dict_int(dict, kSCPropNetProxiesProxyAutoConfigEnable) != 0;
    out.pac_url = dict_string(dict, kSCPropNetProxiesProxyAutoConfigURLString);
    out.discovery = dict_int(dict, kSCPropNetProxiesProxyAutoDiscoveryEnable) != 0;
    out.http = endpoint(dict, kSCPropNetProxiesHTTPEnable, kSCPropNetProxiesHTTPProxy,
                        kSCPropNetProxiesHTTPPort);
    out.https = endpoint(dict, kSCPropNetProxiesHTTPSEnable, kSCPropNetProxiesHTTPSProxy,
                         kSCPropNetProxiesHTTPSPort);
    out.socks = endpoint(dict, kSCPropNetProxiesSOCKSEnable, kSCPropNetProxiesSOCKSProxy,
                         kSCPropNetProxiesSOCKSPort);
    const void* list = CFDictionaryGetValue(dict, kSCPropNetProxiesExceptionsList);
    if (list && CFGetTypeID(list) == CFArrayGetTypeID()) {
        out.exceptions = static_cast<int>(CFArrayGetCount(static_cast<CFArrayRef>(list)));
    }
    CFRelease(dict);
    return out;
}

struct PacState {
    CFArrayRef proxies = nullptr;
    bool done = false;
    bool failed = false;
    std::string error;
};

void on_pac_result(void* client, CFArrayRef proxies, CFErrorRef error) {
    PacState* state = static_cast<PacState*>(client);
    if (error || !proxies) {
        state->failed = true;
        if (error) {
            CFStringRef text = CFErrorCopyDescription(error);
            state->error = cf_to_utf8(text) + " (code " +
                           std::to_string(static_cast<long>(CFErrorGetCode(error))) + ")";
            if (text) CFRelease(text);
        }
    } else {
        state->proxies = static_cast<CFArrayRef>(CFRetain(proxies));
    }
    state->done = true;
    CFRunLoopStop(CFRunLoopGetCurrent());
}

struct PacOutcome {
    bool ok = false;
    std::string summary;    // "PROXY host:port; DIRECT" or the failure
    std::string http_proxy; // first HTTP proxy in the list, "http://host:port"
    long long ms = 0;
};

PacOutcome evaluate_pac(const std::string& script_url, const std::string& target_url) {
    PacOutcome out;
    CFURLRef script = url_from_utf8(script_url);
    CFURLRef target = url_from_utf8(target_url);
    if (!script || !target) {
        out.summary = "bad URL";
        if (script) CFRelease(script);
        if (target) CFRelease(target);
        return out;
    }
    const auto started = std::chrono::steady_clock::now();

    // Same warm-up ACECode does before every evaluation.
    CFDictionaryRef empty = CFDictionaryCreate(kCFAllocatorDefault, nullptr, nullptr, 0,
                                               &kCFTypeDictionaryKeyCallBacks,
                                               &kCFTypeDictionaryValueCallBacks);
    if (empty) {
        CFArrayRef warm_up = CFNetworkCopyProxiesForURL(target, empty);
        if (warm_up) CFRelease(warm_up);
        CFRelease(empty);
    }

    PacState state;
    CFStreamClientContext context = {0, &state, nullptr, nullptr, nullptr};
    CFRunLoopSourceRef source =
        CFNetworkExecuteProxyAutoConfigurationURL(script, target, on_pac_result, &context);
    if (!source) {
        out.summary = "evaluation could not start";
    } else {
        const CFStringRef mode = CFSTR("com.acecode.proxy-probe");
        CFRunLoopAddSource(CFRunLoopGetCurrent(), source, mode);
        const CFAbsoluteTime deadline = CFAbsoluteTimeGetCurrent() + 15.0;
        while (!state.done) {
            const CFTimeInterval left = deadline - CFAbsoluteTimeGetCurrent();
            if (left <= 0) break;
            if (CFRunLoopRunInMode(mode, left, false) == kCFRunLoopRunFinished) break;
        }
        CFRunLoopSourceInvalidate(source);
        CFRunLoopRemoveSource(CFRunLoopGetCurrent(), source, mode);
        CFRelease(source);

        if (!state.done) {
            out.summary = "timed out after 15 s";
        } else if (state.failed) {
            out.summary = "failed: " + (state.error.empty() ? std::string("no detail") : state.error);
        } else {
            out.ok = true;
            const CFIndex count = CFArrayGetCount(state.proxies);
            if (count == 0) out.summary = "(empty list)";
            for (CFIndex i = 0; i < count; ++i) {
                const void* item = CFArrayGetValueAtIndex(state.proxies, i);
                if (!item || CFGetTypeID(item) != CFDictionaryGetTypeID()) continue;
                const CFDictionaryRef dict = static_cast<CFDictionaryRef>(item);
                const std::string type = dict_string(dict, kCFProxyTypeKey);
                const std::string host = dict_string(dict, kCFProxyHostNameKey);
                const int port = dict_int(dict, kCFProxyPortNumberKey);
                std::string entry;
                if (type == cf_to_utf8(kCFProxyTypeNone)) {
                    entry = "DIRECT";
                } else {
                    entry = type + " " + host + ":" + std::to_string(port);
                    const bool http_like = type == cf_to_utf8(kCFProxyTypeHTTP) ||
                                           type == cf_to_utf8(kCFProxyTypeHTTPS);
                    if (http_like && out.http_proxy.empty() && !host.empty()) {
                        out.http_proxy = "http://" + host + ":" + std::to_string(port);
                    }
                }
                if (!out.summary.empty()) out.summary += "; ";
                out.summary += entry;
            }
        }
    }
    if (state.proxies) CFRelease(state.proxies);
    CFRelease(script);
    CFRelease(target);
    out.ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - started)
                 .count();
    return out;
}

std::string auth_names(long mask) {
    std::string names;
    const struct {
        unsigned long bit;
        const char* name;
    } schemes[] = {{CURLAUTH_NEGOTIATE, "Negotiate"},
                   {CURLAUTH_NTLM, "NTLM"},
                   {CURLAUTH_DIGEST, "Digest"},
                   {CURLAUTH_BASIC, "Basic"}};
    for (const auto& scheme : schemes) {
        if (!(static_cast<unsigned long>(mask) & scheme.bit)) continue;
        if (!names.empty()) names += ", ";
        names += scheme.name;
    }
    return names.empty() ? "none" : names;
}

struct RequestOutcome {
    int curl_code = 0;
    long connect_code = 0;
    long http_code = 0;
    long offered = 0;
    std::string error;
    long long ms = 0;
};

RequestOutcome request(const std::string& target, const std::string& proxy, bool negotiate,
                       bool verbose) {
    RequestOutcome out;
    CURL* handle = curl_easy_init();
    if (!handle) {
        out.curl_code = -1;
        return out;
    }
    char error[CURL_ERROR_SIZE] = {0};
    curl_easy_setopt(handle, CURLOPT_URL, target.c_str());
    curl_easy_setopt(handle, CURLOPT_PROXY, proxy.c_str());
    curl_easy_setopt(handle, CURLOPT_NOPROXY, "");
    curl_easy_setopt(handle, CURLOPT_NOBODY, 1L);
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(handle, CURLOPT_TIMEOUT, 25L);
    curl_easy_setopt(handle, CURLOPT_ERRORBUFFER, error);
    // libcurl prints why a Kerberos attempt failed only in its verbose trace.
    if (verbose) curl_easy_setopt(handle, CURLOPT_VERBOSE, 1L);
    if (negotiate) {
        // Same two options ACECode sets: answer a Negotiate challenge with the
        // ticket of whoever is logged in. No user name or password is involved.
        curl_easy_setopt(handle, CURLOPT_PROXYAUTH, static_cast<long>(CURLAUTH_NEGOTIATE));
        curl_easy_setopt(handle, CURLOPT_PROXYUSERPWD, ":");
    }
    const auto started = std::chrono::steady_clock::now();
    out.curl_code = static_cast<int>(curl_easy_perform(handle));
    out.ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - started)
                 .count();
    curl_easy_getinfo(handle, CURLINFO_HTTP_CONNECTCODE, &out.connect_code);
    curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &out.http_code);
    curl_easy_getinfo(handle, CURLINFO_PROXYAUTH_AVAIL, &out.offered);
    out.error = error;
    curl_easy_cleanup(handle);
    return out;
}

// The proxy let the request through: the tunnel was set up (CONNECT 200), or a
// plain-http request came back with something other than 407.
bool passed_proxy(const RequestOutcome& outcome) {
    if (outcome.connect_code == 407 || outcome.http_code == 407) return false;
    if (outcome.connect_code == 200) return true;
    return outcome.curl_code == 0 && outcome.http_code != 0;
}

void print_request(const char* label, const RequestOutcome& outcome) {
    std::printf("[%s] curl=%d connect=%ld http=%ld (%lld ms)", label, outcome.curl_code,
                outcome.connect_code, outcome.http_code, outcome.ms);
    if (outcome.connect_code == 407 || outcome.http_code == 407) {
        std::printf(" proxy offers: %s", auth_names(outcome.offered).c_str());
    }
    if (!outcome.error.empty()) std::printf(" error: %s", outcome.error.c_str());
    std::printf("\n");
}

} // namespace

int main(int argc, char** argv) {
    std::string target = "https://www.baidu.com/";
    std::string proxy;
    std::string pac;
    bool verbose = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--verbose") verbose = true;
    }
    for (int i = 1; i + 1 < argc; ++i) {
        const std::string key = argv[i];
        if (key == "--target") target = argv[i + 1];
        else if (key == "--proxy") proxy = argv[i + 1];
        else if (key == "--pac") pac = argv[i + 1];
    }

    curl_global_init(CURL_GLOBAL_DEFAULT);
    const curl_version_info_data* info = curl_version_info(CURLVERSION_NOW);
    const bool has_gss = (info->features & CURL_VERSION_GSSAPI) != 0;
    const bool has_spnego = (info->features & CURL_VERSION_SPNEGO) != 0;
    std::printf("[curl] %s\n", curl_version());
    std::printf("[curl] GSS-API=%s SPNEGO=%s\n", has_gss ? "yes" : "no", has_spnego ? "yes" : "no");

    const SystemSettings settings = read_system_settings();
    if (!settings.read) {
        std::printf("[system] could not read the system proxy settings\n");
    } else {
        std::printf("[system] pac=%s url=%s discovery=%s http=%s https=%s socks=%s exceptions=%d\n",
                    settings.pac_enabled ? "on" : "off",
                    settings.pac_url.empty() ? "-" : settings.pac_url.c_str(),
                    settings.discovery ? "on" : "off",
                    settings.http.empty() ? "-" : settings.http.c_str(),
                    settings.https.empty() ? "-" : settings.https.c_str(),
                    settings.socks.empty() ? "-" : settings.socks.c_str(), settings.exceptions);
    }
    std::printf("[target] %s\n", target.c_str());

    if (pac.empty() && settings.pac_enabled) pac = settings.pac_url;
    bool pac_ok = true;
    if (!pac.empty()) {
        const PacOutcome first = evaluate_pac(pac, target);
        std::printf("[pac] %s -> %s (%lld ms)\n", pac.c_str(), first.summary.c_str(), first.ms);
        const PacOutcome again = evaluate_pac(pac, target);
        std::printf("[pac] again -> %s (%lld ms)\n", again.summary.c_str(), again.ms);
        pac_ok = first.ok;
        if (proxy.empty()) proxy = first.http_proxy;
    }
    if (proxy.empty() && !settings.https.empty()) proxy = "http://" + settings.https;

    if (proxy.empty()) {
        std::printf("RESULT: pac=%s, no HTTP proxy to test (pass --proxy http://host:port)\n",
                    pac.empty() ? "none" : (pac_ok ? "ok" : "FAILED"));
        return pac_ok ? 0 : 2;
    }
    std::printf("[proxy] %s\n", proxy.c_str());

    const RequestOutcome plain = request(target, proxy, false, false);
    print_request("no sign-in", plain);
    const RequestOutcome signed_in = request(target, proxy, true, verbose);
    print_request("current login", signed_in);

    const bool plain_ok = passed_proxy(plain);
    const bool login_ok = passed_proxy(signed_in);
    std::printf("RESULT: pac=%s, without sign-in=%s, with current login=%s\n",
                pac.empty() ? "none" : (pac_ok ? "ok" : "FAILED"), plain_ok ? "PASS" : "blocked",
                login_ok ? "PASS" : (has_gss ? "blocked" : "blocked (this libcurl has no GSS-API)"));
    curl_global_cleanup();
    return login_ok || plain_ok ? 0 : 1;
}
