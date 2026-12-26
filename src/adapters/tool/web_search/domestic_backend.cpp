#include "domestic_backend.hpp"

#include "bing_cn_backend.hpp"
#include "engine_parsers.hpp"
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
#include <future>
#include <memory>
#include <optional>
#include <unordered_set>
#include <utility>

namespace acecode::web_search {
namespace {

using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;
constexpr std::size_t kMaxBytes = 2 * 1024 * 1024;
constexpr std::size_t kPerEngine = 10;
// 凑够条数后再等多久:百度、搜狗一般 1 秒左右回来,卡住的那家不拖住整次搜索。
// 只靠补位的必应凑够时多等一会儿,给主要来源留机会。
constexpr auto kSettle = std::chrono::milliseconds(1000);
constexpr auto kSettleOnFiller = std::chrono::milliseconds(3000);
constexpr auto kPoll = std::chrono::milliseconds(50);
// 百度对不像浏览器的请求只回一段把地址改成 http 的脚本;各家网页一律用普通浏览器的 UA。
constexpr const char* kBrowserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";

HttpProbeResult request(const std::string& url, const std::string& json_body,
                        int timeout_ms, const std::atomic<bool>* abort) {
    HttpProbeResult out;
    auto proxy = network::proxy_options_with_sign_in(url);
    cpr::Session session;
    session.SetUrl(cpr::Url{url});
    session.SetTimeout(cpr::Timeout{timeout_ms});
    network::apply_proxy_options(session, proxy);
    cpr::Header headers{{"Accept-Language", "zh-CN,zh;q=0.9"}};
    constexpr const char* kOwnAgent = "Mozilla/5.0 (compatible; ACECode-WebSearch/1.0)";
    if (json_body.empty()) {
        // 360 一直用自己的 UA:内网正在按它测 360 的拦截情况,不和这次一起改。
        headers["User-Agent"] = url.rfind("https://www.so.com/", 0) == 0 ? kOwnAgent : kBrowserAgent;
        headers["Accept"] = "text/html,application/xhtml+xml";
    } else {
        headers["User-Agent"] = kOwnAgent;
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
    out.proxy_auth = network::note_proxy_auth_result(session, proxy, response);
    if (const auto retry = response.header.find("Retry-After"); retry != response.header.end()) {
        out.retry_after_seconds = retry_after_seconds(retry->second);
    }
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
    if (response.proxy_auth || response.status_code == 407) {
        return SearchError{SearchError::Kind::ProxyAuth, "proxy sign-in required", source};
    }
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
                       std::move(message), source, response.retry_after_seconds};
}

// 各家的跳转链(点了才跳到真实地址)不当结果地址:解析不出真实地址的条目宁可丢掉。
bool wrapper_link(std::string_view host, std::string_view path) {
    const auto on = [host](std::string_view domain) {
        return host == domain || (host.size() > domain.size() &&
                                  host.substr(host.size() - domain.size()) == domain &&
                                  host[host.size() - domain.size() - 1] == '.');
    };
    return ((on("so.com") || on("baidu.com") || on("sogou.com")) && path.substr(0, 5) == "/link") ||
           (on("bing.com") && path.substr(0, 4) == "/ck/");
}

bool usable_url(const std::string& url, std::string_view normalized) {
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
    const auto host_end = rest.find_first_of("/?");
    auto host = rest.substr(0, host_end);
    host = host.substr(0, host.find(':'));
    const auto path = host_end == std::string_view::npos ? std::string_view{} : rest.substr(host_end);
    return !wrapper_link(host, path);
}

bool title_looks_like_verification(std::string_view title) {
    for (const char* marker : {"访问验证", "访问异常", "异常访问", "人机验证", "安全验证", "验证码"}) {
        if (title.find(marker) != std::string_view::npos) return true;
    }
    return false;
}

// 360 的人机验证 / 访问异常页。只在没有结果条目时调用,所以正文里的字样也能认
// (异常页的标题可能就是「搜索词_360搜索」,只看标题会漏)。
bool looks_like_so360_challenge(const HttpProbeResult& response, const std::string& title) {
    if (title_looks_like_verification(title)) return true;
    for (const char* marker : {"wappass.so.com", "qcaptcha", "访问异常", "异常访问",
                           "访问出现异常", "人机验证", "完成验证"}) {
        if (response.body.find(marker) != std::string::npos) return true;
    }
    return false;
}

using VisitHit = std::function<bool(SearchHit)>;
using PageParser = void (*)(std::string_view, const std::function<bool(SearchHit)>&);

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
            LOG_INFO("[web_search] so360 verification page: " + page);
            return SearchError{SearchError::Kind::Verification, "verification required (" + page + ")", "so360", 0, true};
        }
        // 360 自己的结果页标题是「<搜索词>_360搜索」:真的没结果,或页面结构变了。
        constexpr std::string_view kResultsTitleSuffix = "_360搜索";
        if (title.size() >= kResultsTitleSuffix.size() &&
            std::string_view(title).substr(title.size() - kResultsTitleSuffix.size()) == kResultsTitleSuffix) {
            return {}; // Recognized results page. No hits alone should not pause the source.
        }
        // 其它页面(网关提示页、反爬页)按原样报出标题与 Server / Via,方便判断是谁拦的。
        // 也算一次被拦:浏览器里打开后,是验证页用户就能过,是网关页用户也能看到原因。
        LOG_INFO("[web_search] so360 unexpected page: " + page);
        return SearchError{SearchError::Kind::Verification, "unexpected page (" + page + ")", "so360", 0, true};
    }
    return {};
}

void visit_bing_results(std::string_view html, const std::function<bool(SearchHit)>& visit) {
    auto parsed = parse_bing_cn_html(html, static_cast<int>(kPerEngine));
    auto* hits = std::get_if<std::vector<SearchHit>>(&parsed);
    if (!hits) return;
    for (auto& hit : *hits) {
        hit.backend_name = "bing";
        if (!visit(std::move(hit))) return;
    }
}

// 百度 / 搜狗 / 必应:没有结果条目时只报页面标题、大小与 Server / Via,验证页单独说。
// 不为没见过的拦截页猜字样;日志里的页面描述留给内网排查。
std::optional<SearchError> read_html_engine(const char* engine, PageParser parse,
                                            const HttpProbeResult& response, const VisitHit& visit) {
    if (auto error = http_error(response, engine)) return error;
    bool saw_result = false;
    parse(response.body, [&saw_result, &visit](SearchHit hit) {
        saw_result = true;
        return visit(std::move(hit));
    });
    if (saw_result) return {};
    const auto page = describe_http_page(response.status_code, response.body, response.server);
    if (title_looks_like_verification(html_title(response.body))) {
        LOG_INFO(std::string("[web_search] ") + engine + " verification page: " + page);
        return SearchError{SearchError::Kind::Verification, "verification required (" + page + ")", engine};
    }
    LOG_INFO(std::string("[web_search] ") + engine + " page without results: " + page);
    return SearchError{SearchError::Kind::Parse, "no results (" + page + ")", engine};
}

// 结果条目的统一整形(HTTP 路径与浏览器路径共用):标题折叠截断、去掉不可用与重复地址。
bool accept_hit(SearchHit& hit, std::unordered_set<std::string>& seen) {
    hit.title = truncate_with_ellipsis(collapse_whitespace(hit.title), 512);
    if (hit.url.size() > 4096 || hit.title.empty()) return false;
    auto normalized = normalize_url_for_dedup(hit.url);
    if (!usable_url(hit.url, normalized) || !seen.insert(std::move(normalized)).second) {
        return false;
    }
    hit.snippet = truncate_with_ellipsis(collapse_whitespace(hit.snippet), 2000);
    return true;
}

struct Engine {
    const char* name;
    std::string url;
    std::string body;     // 非空 = POST JSON
    bool filler = false;  // 只在其它几家凑不够条数时补位
};

std::vector<Engine> engines_for(std::string_view query, int limit) {
    const auto q = utils::percent_encode_query_component(query);
    const Json body{{"query", query}, {"zone", "cn"}, {"language", "zh-CN"}, {"max_results", limit}};
    return {
        {"anysearch", "https://api.anysearch.com/v1/search", body.dump()},
        {"baidu", "https://www.baidu.com/s?wd=" + q + "&ie=utf-8", {}},
        {"sogou", "https://www.sogou.com/web?query=" + q, {}},
        {"so360", so360_search_url(query), {}},
        // ensearch=1 是必应的国际版结果。
        {"bing", "https://cn.bing.com/search?q=" + q + "&ensearch=1", {}, true},
    };
}

struct EngineOutcome {
    bool done = false;
    std::vector<SearchHit> hits;
    std::optional<SearchError> error;

    std::string diagnostic() const {
        if (!done) return "not waited for";
        if (error) return error->message;
        return hits.empty() ? "no organic results found" : std::to_string(hits.size());
    }
};

EngineOutcome read_engine(const Engine& engine, const HttpProbeResult& response) {
    EngineOutcome out;
    out.done = true;
    std::unordered_set<std::string> seen;
    const VisitHit visit = [&out, &seen](SearchHit hit) {
        if (accept_hit(hit, seen)) out.hits.push_back(std::move(hit));
        return out.hits.size() < kPerEngine;
    };
    const std::string_view name = engine.name;
    if (name == "anysearch") out.error = read_anysearch(response, visit);
    else if (name == "so360") out.error = read_so360(response, visit);
    else if (name == "baidu") out.error = read_html_engine("baidu", visit_baidu_results, response, visit);
    else if (name == "sogou") out.error = read_html_engine("sogou", visit_sogou_results, response, visit);
    else out.error = read_html_engine("bing", visit_bing_results, response, visit);
    return out;
}

// 各家轮流取一条、按地址去重,补位的来源最后才用。
std::vector<SearchHit> merge_hits(const std::vector<Engine>& engines,
                                  const std::vector<EngineOutcome>& outcomes, std::size_t limit) {
    std::vector<SearchHit> merged;
    std::unordered_set<std::string> seen;
    std::vector<std::size_t> next(engines.size(), 0);
    for (const bool filler : {false, true}) {
        bool progress = true;
        while (progress && merged.size() < limit) {
            progress = false;
            for (std::size_t i = 0; i < engines.size() && merged.size() < limit; ++i) {
                if (engines[i].filler != filler) continue;
                const auto& hits = outcomes[i].hits;
                while (next[i] < hits.size()) {
                    const auto& hit = hits[next[i]++];
                    if (!seen.insert(normalize_url_for_dedup(hit.url)).second) continue;
                    merged.push_back(hit);
                    progress = true;
                    break;
                }
            }
        }
    }
    return merged;
}

std::size_t unique_hits(const std::vector<Engine>& engines,
                        const std::vector<EngineOutcome>& outcomes, bool with_filler) {
    std::unordered_set<std::string> seen;
    for (std::size_t i = 0; i < engines.size(); ++i) {
        if (engines[i].filler && !with_filler) continue;
        for (const auto& hit : outcomes[i].hits) seen.insert(normalize_url_for_dedup(hit.url));
    }
    return seen.size();
}

// 一次搜索一行日志:每家拿到几条或为什么没有,内网排查看这一行就够。
std::string engine_summary(const std::vector<Engine>& engines,
                           const std::vector<EngineOutcome>& outcomes) {
    std::string line;
    for (std::size_t i = 0; i < engines.size(); ++i) {
        if (!line.empty()) line += ", ";
        line += engines[i].name;
        line += ' ';
        line += outcomes[i].diagnostic();
    }
    return line;
}

int remaining_ms(Clock::time_point deadline) {
    return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - Clock::now()).count());
}

} // namespace

bool so360_title_looks_like_challenge(std::string_view title) {
    return title_looks_like_verification(title);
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

DomesticBackend::DomesticBackend(int timeout_ms, DomesticFetchFn fetch, SavedSignInFn saved_sign_in)
    : timeout_ms_(timeout_ms), saved_sign_in_(std::move(saved_sign_in)) {
    if (fetch) {
        fetch_ = std::move(fetch);
        return;
    }
    fetch_ = request;
    if (!saved_sign_in_) {
        saved_sign_in_ = [](const std::string& url) {
            return network::proxy_options_with_sign_in(url).stored_credential;
        };
    }
}

std::variant<SearchResponse, SearchError>
DomesticBackend::search(std::string_view query, int limit, const std::atomic<bool>* abort) {
    const auto start = Clock::now();
    const auto deadline = start + std::chrono::milliseconds(timeout_ms_);
    const auto cancelled = [abort] { return abort && abort->load(); };
    const SearchError aborted{SearchError::Kind::Network, "aborted", name()};
    if (cancelled()) return aborted;

    limit = std::clamp(limit, 1, 10);
    const auto engines = engines_for(query, limit);
    std::vector<EngineOutcome> outcomes(engines.size());

    std::vector<Clock::time_point> started(engines.size());
    for (std::size_t i = 0; i < engines.size(); ++i) {
        if (auto pause = health.paused(engines[i].name)) {
            outcomes[i].done = true;
            outcomes[i].error = std::move(pause);
        }
    }
    auto finish = [&](std::size_t i, const HttpProbeResult& response) {
        outcomes[i] = read_engine(engines[i], response);
        if (cancelled()) return;
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started[i]);
        const auto& error = outcomes[i].error;
        health.record(engines[i].name, error ? &*error : nullptr, static_cast<int>(ms.count()));
    };

    // 带着保存的代理账号时先发一个:被代理拒绝(407)就不再发其它几家,账号已按拒绝处理。
    std::size_t lead = engines.size();
    for (std::size_t i = 0; saved_sign_in_ && i < engines.size(); ++i) {
        if (!outcomes[i].done && saved_sign_in_(engines[i].url)) {
            lead = i;
            break;
        }
    }
    if (lead < engines.size()) {
        const auto failures = network::proxy_auth_failure_count();
        // 最多用一半时间:它卡住(不是被代理拒绝)时,其余几家还有时间。
        const int lead_budget = (std::max)(1, timeout_ms_ / 2);
        started[lead] = Clock::now();
        finish(lead, fetch_(engines[lead].url, engines[lead].body, lead_budget, abort));
        if (cancelled()) return aborted;
        if (network::proxy_auth_failure_count() != failures ||
            (outcomes[lead].error && outcomes[lead].error->kind == SearchError::Kind::ProxyAuth)) {
            LOG_INFO("[web_search] domestic: proxy rejected the saved sign-in; other sources not tried");
            auto error = outcomes[lead].error.value_or(
                SearchError{SearchError::Kind::Network, "proxy requires sign-in", engines[lead].name});
            error.message = "no usable domestic web results; " + std::string(engines[lead].name) +
                            ": " + error.message;
            error.backend_name = name();
            return error;
        }
    }

    // 其余几家并发。stop 置位后各请求在下一次进度回调里结束(用户中止、到截止时间、
    // 凑够条数后等满 kSettle)。
    std::atomic<bool> stop{false};
    const std::atomic<bool>* stop_flag = &stop;
    std::vector<std::future<HttpProbeResult>> pending(engines.size());
    for (std::size_t i = 0; i < engines.size(); ++i) {
        if (outcomes[i].done) continue;
        const int budget = remaining_ms(deadline);
        if (budget <= 0) continue;
        started[i] = Clock::now();
        pending[i] = std::async(std::launch::async,
            [fetch = fetch_, url = engines[i].url, body = engines[i].body, budget, stop_flag] {
                try {
                    return fetch(url, body, budget, stop_flag);
                } catch (const std::exception& e) {
                    HttpProbeResult failed;
                    failed.error_message = e.what();
                    return failed;
                }
            });
    }

    std::optional<Clock::time_point> settle_at;
    for (;;) {
        std::future<HttpProbeResult>* waiting = nullptr;
        for (std::size_t i = 0; i < engines.size(); ++i) {
            if (!pending[i].valid()) continue;
            if (pending[i].wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                finish(i, pending[i].get());
            } else if (!waiting) {
                waiting = &pending[i];
            }
        }
        if (!waiting) break;
        const auto now = Clock::now();
        if (cancelled() || now >= deadline) break;
        const auto enough = static_cast<std::size_t>(limit);
        for (const auto& [with_filler, wait] : {std::pair{false, kSettle}, std::pair{true, kSettleOnFiller}}) {
            if (unique_hits(engines, outcomes, with_filler) >= enough &&
                (!settle_at || now + wait < *settle_at)) {
                settle_at = now + wait;
            }
        }
        if (settle_at && now >= *settle_at) break;
        waiting->wait_for(kPoll);
    }
    const bool timed_out = Clock::now() >= deadline && (!settle_at || *settle_at >= deadline);
    stop.store(true);
    for (std::size_t i = 0; i < pending.size(); ++i) {
        if (!pending[i].valid()) continue;
        pending[i].get();
        // Early settlement and user cancellation are not source outages.
        if (timed_out && !cancelled()) finish(i, HttpProbeResult{0, {}, "timed out"});
    }
    if (cancelled()) return aborted;

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now() - start).count();
    LOG_INFO("[web_search] domestic: " + engine_summary(engines, outcomes) + " (" +
             std::to_string(elapsed) + " ms)");

    SearchResponse out;
    out.backend_name = name();
    out.hits = merge_hits(engines, outcomes, static_cast<std::size_t>(limit));
    if (out.hits.empty()) {
        std::string message = "no usable domestic web results";
        for (std::size_t i = 0; i < engines.size(); ++i) {
            message += "; ";
            message += engines[i].name;
            message += ": ";
            message += outcomes[i].diagnostic();
        }
        SearchError failure{SearchError::Kind::Network, std::move(message), name()};
        for (const auto& outcome : outcomes) {
            if (outcome.error && outcome.error->so360_challenge) failure.so360_challenge = true;
        }
        return failure;
    }
    out.duration_ms = static_cast<int>(elapsed);
    return out;
}

} // namespace acecode::web_search
