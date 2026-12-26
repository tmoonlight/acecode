#include "page_transport.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <sys/socket.h>
#endif

#include "html_utils.hpp"
#include "network/proxy_auth.hpp"
#include "network/proxy_resolver.hpp"
#include "page_reader.hpp"

#include <cpr/cpr.h>
#include <curl/urlapi.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string_view>

namespace acecode::web_search {
namespace {

using Clock = std::chrono::steady_clock;
constexpr std::size_t kMaxBodyBytes = 3 * 1024 * 1024;

std::string lower_ascii(std::string value) {
    for (char& c : value) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    return value;
}

bool public_host(const std::string& host) {
    if (network::is_direct_local_host(host)) return false;
    if (host.find(':') != std::string::npos) {
        return network::host_matches_cidr(host, "2000::/3") &&
               !network::host_matches_cidr(host, "2001:db8::/32") &&
               !network::host_matches_cidr(host, "2002::/16");
    }
    for (const char* range : {"0/8", "100.64/10", "192.0.0/24", "192.0.2/24", "198.18/15",
                              "198.51.100/24", "203.0.113/24", "224/3"}) {
        if (network::host_matches_cidr(host, range)) return false;
    }
    return true;
}

// libcurl calls this for each resolved direct destination before connect.
// The accepted socket is owned and closed by libcurl.
curl_socket_t open_public_socket(void* data, curlsocktype, curl_sockaddr* address) noexcept {
    char host[NI_MAXHOST]{};
    try {
        if (getnameinfo(&address->addr, address->addrlen, host, sizeof(host), nullptr, 0,
                        NI_NUMERICHOST) == 0 && public_host(host)) {
            return ::socket(address->family, address->socktype, address->protocol);
        }
    } catch (...) {
        // No C++ exceptions across the C callback boundary.
    }
    *static_cast<bool*>(data) = true;
    return CURL_SOCKET_BAD;
}

// 跳转地址(可能是相对地址)按当前地址解析成绝对地址;解析不了返回空。
std::string resolve_location(const std::string& base, const std::string& location) {
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> parsed(curl_url(), curl_url_cleanup);
    if (!parsed || curl_url_set(parsed.get(), CURLUPART_URL, base.c_str(), 0) != CURLUE_OK ||
        curl_url_set(parsed.get(), CURLUPART_URL, location.c_str(), 0) != CURLUE_OK) {
        return {};
    }
    char* value = nullptr;
    if (curl_url_get(parsed.get(), CURLUPART_URL, &value, 0) != CURLUE_OK || !value) return {};
    std::string out(value);
    curl_free(value);
    return out;
}

} // namespace

bool readable_result_url(const std::string& url) {
    if (url.empty() || url.size() > 4096 ||
        std::any_of(url.begin(), url.end(), [](unsigned char c) {
            return c <= 0x20 || c == 0x7f || c == '\\';
        })) return false;
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> parsed(curl_url(), curl_url_cleanup);
    if (!parsed || curl_url_set(parsed.get(), CURLUPART_URL, url.c_str(), CURLU_DISALLOW_USER) != CURLUE_OK) {
        return false;
    }
    const auto part = [&parsed](CURLUPart which) {
        char* value = nullptr;
        if (curl_url_get(parsed.get(), which, &value, 0) != CURLUE_OK || !value) return std::string{};
        std::string out(value);
        curl_free(value);
        return out;
    };
    const std::string scheme = lower_ascii(part(CURLUPART_SCHEME));
    if (scheme != "http" && scheme != "https") return false;
    std::string host = lower_ascii(part(CURLUPART_HOST));
    if (!host.empty() && host.back() == '.') host.pop_back();
    if (host.empty() || !part(CURLUPART_ZONEID).empty()) return false;
    for (const std::string_view suffix : {".localhost", ".local", ".internal", ".lan", ".home.arpa"}) {
        if (host.size() >= suffix.size() && host.compare(host.size() - suffix.size(), suffix.size(), suffix) == 0) {
            return false;
        }
    }
    return (host.front() == '[' || host.find('.') != std::string::npos) && public_host(host);
}

PageResponse public_get(const std::string& url, const std::string& accept, int timeout_ms,
                        const std::atomic<bool>* abort) {
    PageResponse page;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    std::string current = url;
    auto& body = page.body;
    cpr::Response response;
    // 不让 curl 自动跟随跳转:每一跳先确认还是公网地址再发请求(公网结果可能跳到本机 daemon)。
    for (int hop = 0;; ++hop) {
        if (abort && abort->load()) {
            page.error = "aborted";
            return page;
        }
        if (!readable_result_url(current)) {
            page.error = "redirected to a non-public address";
            page.browser_may_help = false;
            return page;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - Clock::now()).count();
        if (remaining <= 0) {
            page.error = "request failed: timed out";
            return page;
        }
        auto proxy = network::proxy_options_with_sign_in(current);
        bool blocked = false;
        cpr::Session session;
        session.SetUrl(cpr::Url{current});
        session.SetTimeout(cpr::Timeout{static_cast<int>(remaining)});
        session.SetRedirect(cpr::Redirect{false});
        network::apply_proxy_options(session, proxy);
        CURL* handle = session.GetCurlHolder()->handle;
        // The configured proxy handles remote DNS. The resolver already applied its bypass list.
        if (proxy.resolved.url.empty()) {
            curl_easy_setopt(handle, CURLOPT_PROXY, "");
            if (curl_easy_setopt(handle, CURLOPT_OPENSOCKETDATA, &blocked) != CURLE_OK ||
                curl_easy_setopt(handle, CURLOPT_OPENSOCKETFUNCTION, open_public_socket) != CURLE_OK) {
                page.error = "cannot validate destination";
                return page;
            }
        } else {
            curl_easy_setopt(handle, CURLOPT_NOPROXY, "");
        }
        session.SetHeader(cpr::Header{
            {"Accept", accept},
            {"Accept-Language", "zh-CN,zh;q=0.9,en;q=0.8"},
            {"User-Agent", "Mozilla/5.0 (compatible; ACECode-WebSearch/1.0)"}});
        body.clear();
        session.SetProgressCallback(cpr::ProgressCallback{
            [abort](auto, auto, auto, auto, intptr_t) { return !abort || !abort->load(); }});
        session.SetWriteCallback(cpr::WriteCallback{[&body](std::string_view chunk, intptr_t) {
            if (chunk.size() > kMaxBodyBytes - body.size()) return false;
            body.append(chunk);
            return true;
        }});
        response = session.Get();
        if (network::note_proxy_auth_result(session, proxy, response)) {
            page.error = "proxy sign-in required";
            return page;
        }
        if (blocked && response.error.code != cpr::ErrorCode::OK) {
            page.error = "non-public destination";
            return page;
        }
        if (response.error.code != cpr::ErrorCode::OK) {
            page.browser_may_help = true;
            const auto note = network_failure_note(response.error.message);
            page.error = note.empty() ? "request failed" : "request failed: " + note;
            return page;
        }
        const long status = response.status_code;
        if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) break;
        const auto location = response.header.find("Location");
        current = location == response.header.end() || hop >= 5
            ? std::string{} : resolve_location(current, location->second);
        if (current.empty()) {
            page.error = hop >= 5 ? "too many redirects" : "HTTP " + std::to_string(status);
            page.browser_may_help = false;
            return page;
        }
    }
    if (response.status_code != 200) {
        const long status = response.status_code;
        page.error = "HTTP " + std::to_string(status);
        // 目标站点限流时不再用浏览器重复请求。
        page.browser_may_help = status == 403 || status >= 500;
        return page;
    }
    const auto type_header = response.header.find("Content-Type");
    page.content_type = type_header == response.header.end() ? std::string{} : type_header->second;
    return page;
}

} // namespace acecode::web_search
