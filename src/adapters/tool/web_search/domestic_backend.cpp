#include "domestic_backend.hpp"

#include "html_utils.hpp"
#include "network/proxy_auth.hpp"
#include "network/proxy_resolver.hpp"
#include "so360_parser.hpp"
#include "utils/logger.hpp"
#include "utils/url_encoding.hpp"

#include <cpr/cpr.h>
#include <curl/urlapi.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <unordered_set>
#include <utility>

namespace acecode::web_search {
namespace {

using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;
constexpr std::size_t kMaxBytes = 2 * 1024 * 1024;

HttpProbeResult request(const std::string& url, const std::string& json_body,
                        int timeout_ms, const std::atomic<bool>* abort) {
    HttpProbeResult out;
    auto proxy = network::proxy_options_with_sign_in(url);
    cpr::Session session;
    session.SetUrl(cpr::Url{url});
    session.SetTimeout(cpr::Timeout{timeout_ms});
    network::apply_proxy_options(session, proxy);
    cpr::Header headers{{"Accept-Language", "zh-CN,zh;q=0.9"},
                        {"User-Agent", "Mozilla/5.0 (compatible; ACECode-WebSearch/1.0)"}};
    if (json_body.empty()) {
        headers["Accept"] = "text/html";
    } else {
        headers["Content-Type"] = "application/json";
        headers["Accept"] = "application/json";
        session.SetBody(cpr::Body{json_body});
    }
    session.SetHeader(headers);
    session.SetProgressCallback(cpr::ProgressCallback{
        [abort](auto, auto, auto, auto, intptr_t) { return !abort || !abort->load(); }});
    session.SetWriteCallback(cpr::WriteCallback{[&out](std::string_view chunk, intptr_t) {
        if (chunk.size() > kMaxBytes - out.body.size()) return false;
        out.body.append(chunk);
        return true;
    }});
    const auto response = json_body.empty() ? session.Get() : session.Post();
    network::note_proxy_auth_result(session, proxy, response);
    {
        const auto server = response.header.find("Server");
        const auto via = response.header.find("Via");
        out.server = server_note(server == response.header.end() ? std::string{} : server->second,
                                 via == response.header.end() ? std::string{} : via->second);
    }
    out.status_code = response.error.code == cpr::ErrorCode::OK ? response.status_code : 0;
    if (out.status_code == 0) out.error_message = response.error.message;
    return out;
}

std::optional<SearchError> http_error(const HttpProbeResult& response, const char* source) {
    if (response.status_code == 200 && response.body.size() <= kMaxBytes) return {};
    if (response.status_code == 200) {
        return SearchError{SearchError::Kind::Parse, "response too large", source};
    }
    const bool limited = response.status_code == 402 || response.status_code == 429;
    std::string message = describe_http_page(response.status_code, response.body, response.server);
    if (response.status_code != 0) LOG_INFO(std::string("[web_search] ") + source + " unexpected response: " + message);
    if (response.status_code == 0) {
        const auto note = network_failure_note(response.error_message);
        message = note.empty() ? std::string("request failed") : "request failed: " + note;
    }
    return SearchError{limited ? SearchError::Kind::RateLimited : SearchError::Kind::Network,
                       std::move(message), source};
}

bool usable_url(const std::string& url, std::string_view normalized, bool from_so360) {
    auto rest = normalized;
    if (rest.substr(0, 8) == "https://") rest.remove_prefix(8);
    else if (rest.substr(0, 7) == "http://") rest.remove_prefix(7);
    else return false;
    if (rest.empty() || rest.front() == '/' || rest.front() == '?') return false;
    if (std::any_of(url.begin(), url.end(), [](unsigned char c) {
            return c <= 0x20 || c == 0x7f || c == '\\';
        })) return false;
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> parsed(curl_url(), curl_url_cleanup);
    if (!parsed || curl_url_set(parsed.get(), CURLUPART_URL, url.c_str(), CURLU_DISALLOW_USER)
            != CURLUE_OK) return false;
    if (!from_so360) return true;
    const auto host = rest.substr(0, rest.find_first_of(":/?"));
    const auto path = rest.find_first_of("/?");
    return !((host == "so.com" || host == "www.so.com") && path != std::string_view::npos &&
             rest.substr(path, 5) == "/link");
}

std::atomic<std::uint64_t> g_so360_challenges{0};

// 360 的人机验证 / 访问异常页。只在没有结果条目时调用,所以正文里的字样也能认
// (异常页的标题可能就是「搜索词_360搜索」,只看标题会漏)。
bool looks_like_so360_challenge(const HttpProbeResult& response, const std::string& title) {
    if (so360_title_looks_like_challenge(title)) return true;
    for (const char* marker : {"wappass.so.com", "qcaptcha", "访问异常", "异常访问",
                           "访问出现异常", "人机验证", "完成验证"}) {
        if (response.body.find(marker) != std::string::npos) return true;
    }
    return false;
}

using VisitHit = std::function<bool(SearchHit)>;

std::string field(const Json& obj, const char* key) {
    const auto it = obj.find(key);
    return it != obj.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

std::optional<SearchError> read_anysearch(const HttpProbeResult& response, const VisitHit& visit) {
    if (auto error = http_error(response, "anysearch")) return error;
    const auto root = Json::parse(response.body, nullptr, false);
    const auto data = root.find("data");
    const auto code = root.find("code");
    if (code == root.end() || *code != 0 || data == root.end() || !data->is_object()) {
        return SearchError{SearchError::Kind::Parse, "invalid search response", "anysearch"};
    }
    const auto results = data->find("results");
    if (results == data->end() || !results->is_array()) {
        return SearchError{SearchError::Kind::Parse, "missing results", "anysearch"};
    }
    for (const auto& item : *results) {
        SearchHit hit;
        hit.title = field(item, "title");
        hit.url = field(item, "url");
        hit.snippet = field(item, "snippet");
        hit.backend_name = "anysearch";
        if (!visit(std::move(hit))) break;
    }
    return {};
}

std::optional<SearchError> read_so360(const HttpProbeResult& response, const VisitHit& visit) {
    if (auto error = http_error(response, "so360")) return error;
    bool saw_result = false;
    visit_so360_results(response.body, [&saw_result, &visit](SearchHit hit) {
        saw_result = true;
        return visit(std::move(hit));
    });
    if (!saw_result) {
        const auto title = html_title(response.body);
        const auto page = describe_http_page(response.status_code, response.body, response.server);
        if (looks_like_so360_challenge(response, title)) {
            g_so360_challenges.fetch_add(1);
            LOG_INFO("[web_search] so360 verification page: " + page);
            return SearchError{SearchError::Kind::RateLimited, "verification required (" + page + ")", "so360"};
        }
        // 360 自己的结果页标题是「<搜索词>_360搜索」:真的没结果,或页面结构变了。
        constexpr std::string_view kResultsTitleSuffix = "_360搜索";
        if (title.size() >= kResultsTitleSuffix.size() &&
            std::string_view(title).substr(title.size() - kResultsTitleSuffix.size()) == kResultsTitleSuffix) {
            return SearchError{SearchError::Kind::Parse, "no organic results found", "so360"};
        }
        // 其它页面(网关提示页、反爬页)按原样报出标题与 Server / Via,方便判断是谁拦的。
        // 也算一次被拦:浏览器里打开后,是验证页用户就能过,是网关页用户也能看到原因。
        g_so360_challenges.fetch_add(1);
        LOG_INFO("[web_search] so360 unexpected page: " + page);
        return SearchError{SearchError::Kind::Network, "unexpected page (" + page + ")", "so360"};
    }
    return {};
}

// 结果条目的统一整形(HTTP 路径与浏览器路径共用):标题折叠截断、去掉不可用与重复地址。
bool accept_hit(SearchHit& hit, std::unordered_set<std::string>& seen) {
    hit.title = truncate_with_ellipsis(collapse_whitespace(hit.title), 512);
    if (hit.url.size() > 4096 || hit.title.empty()) return false;
    auto normalized = normalize_url_for_dedup(hit.url);
    if (!usable_url(hit.url, normalized, hit.backend_name == "so360") ||
        !seen.insert(std::move(normalized)).second) {
        return false;
    }
    hit.snippet = truncate_with_ellipsis(collapse_whitespace(hit.snippet), 2000);
    return true;
}

} // namespace

bool so360_title_looks_like_challenge(std::string_view title) {
    for (const char* marker : {"访问验证", "访问异常", "异常访问", "人机验证", "安全验证", "验证码"}) {
        if (title.find(marker) != std::string_view::npos) return true;
    }
    return false;
}

std::uint64_t so360_challenge_count() {
    return g_so360_challenges.load();
}

std::string so360_search_url(std::string_view query) {
    return "https://www.so.com/s?q=" + utils::percent_encode_query_component(query);
}

std::vector<SearchHit> so360_hits_from_html(std::string_view html, int limit) {
    std::vector<SearchHit> hits;
    std::unordered_set<std::string> seen;
    const auto max_hits = static_cast<std::size_t>(std::clamp(limit, 1, 10));
    visit_so360_results(html, [&hits, &seen, max_hits](SearchHit hit) {
        if (accept_hit(hit, seen)) hits.push_back(std::move(hit));
        return hits.size() < max_hits;
    });
    return hits;
}

DomesticBackend::DomesticBackend(int timeout_ms, DomesticFetchFn fetch)
    : timeout_ms_(timeout_ms), fetch_(fetch ? std::move(fetch) : request) {}

std::variant<SearchResponse, SearchError>
DomesticBackend::search(std::string_view query, int limit, const std::atomic<bool>* abort) {
    const auto start = Clock::now();
    const auto deadline = start + std::chrono::milliseconds(timeout_ms_);
    const auto cancelled = [abort] { return abort && abort->load(); };
    const SearchError aborted{SearchError::Kind::Network, "aborted", name()};
    if (cancelled()) return aborted;

    limit = std::clamp(limit, 1, 10);
    SearchResponse out;
    out.backend_name = name();
    std::unordered_set<std::string> seen;
    const auto visit = [&seen, &out, cancelled, limit](SearchHit hit) {
        if (accept_hit(hit, seen)) out.hits.push_back(std::move(hit));
        return !cancelled() && out.hits.size() < static_cast<std::size_t>(limit);
    };
    auto record = [&out](const std::optional<SearchError>& error) {
        if (error) out.warnings.push_back(error->backend_name + ": " + error->message);
    };

    const Json body{{"query", query}, {"zone", "cn"}, {"language", "zh-CN"}, {"max_results", limit}};
    const auto primary = fetch_("https://api.anysearch.com/v1/search", body.dump(),
                                (std::max)(1, timeout_ms_ / 2), abort);
    if (cancelled()) return aborted;
    record(read_anysearch(primary, visit));
    if (cancelled()) return aborted;
    if (out.hits.size() < static_cast<std::size_t>(limit)) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - Clock::now()).count();
        if (remaining > 0) {
            const auto url = so360_search_url(query);
            const auto secondary = fetch_(url, {}, static_cast<int>(remaining), abort);
            if (cancelled()) return aborted;
            record(read_so360(secondary, visit));
        } else {
            out.warnings.emplace_back("so360: search deadline reached");
        }
    }
    if (cancelled()) return aborted;
    if (out.hits.empty()) {
        std::string message = "no usable domestic web results";
        for (const auto& warning : out.warnings) message += "; " + warning;
        return SearchError{SearchError::Kind::Network, std::move(message), name()};
    }
    out.duration_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now() - start).count());
    return out;
}

} // namespace acecode::web_search
