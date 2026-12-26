#include "web_search_tool.hpp"

#include "backend.hpp"
#include "backend_router.hpp"
#include "domestic_backend.hpp"
#include "html_utils.hpp"
#include "llm/tool_icons.hpp"
#include "network/proxy_auth.hpp"
#include "page_reader.hpp"
#include "so360_browser.hpp"
#include "utils/logger.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <sstream>
#include <string>

namespace acecode::web_search {

namespace {

constexpr const char* kToolName = "web_search";
constexpr std::size_t kMaxQueryCodepoints = 200;
// 代理要求登录(407)且登录框已送到页面时,等用户填写的上限。
constexpr std::chrono::seconds kProxySignInWait{120};

std::size_t utf8_codepoint_count(std::string_view text) {
    std::size_t count = 0;
    for (unsigned char c : text) {
        if ((c & 0xC0) != 0x80) ++count;
    }
    return count;
}

std::string trim(const std::string& s) {
    std::size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    std::size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

std::string truncate(const std::string& s, std::size_t max) {
    return truncate_with_ellipsis(s, max);
}

std::string error_kind_str(SearchError::Kind k) {
    switch (k) {
        case SearchError::Kind::Network:     return "Network";
        case SearchError::Kind::Parse:       return "Parse";
        case SearchError::Kind::RateLimited: return "RateLimited";
        case SearchError::Kind::Verification: return "Verification";
        case SearchError::Kind::ProxyAuth:   return "ProxyAuth";
        case SearchError::Kind::Disabled:    return "Disabled";
    }
    return "Unknown";
}

ToolSummary make_success_summary(const std::string& query,
                                  const SearchResponse& resp) {
    ToolSummary s;
    s.icon = "S"; // Search
    s.verb = "web_search";
    std::string q = truncate(query, 40);
    s.object = "\"" + q + "\"";
    s.metrics.push_back({"results", std::to_string(resp.hits.size())});
    s.metrics.push_back({"backend", resp.backend_name});
    s.metrics.push_back({"time", format_duration_compact(resp.duration_ms)});
    return s;
}

ToolSummary make_error_summary(const std::string& query, const SearchError& err) {
    ToolSummary s;
    s.icon = "!";
    s.verb = "web_search";
    std::string q = truncate(query, 40);
    s.object = "\"" + q + "\"";
    s.metrics.push_back({"failed", error_kind_str(err.kind)});
    s.metrics.push_back({"err", truncate(err.message, 80)});
    if (!err.backend_name.empty()) {
        s.metrics.push_back({"backend", err.backend_name});
    }
    return s;
}

ToolResult execute_search(const std::string& arguments_json,
                          const ToolContext& ctx,
                          BackendRouter* router,
                          const WebSearchConfig* cfg) {
    std::string query;
    int requested_limit = 0;
    int fetch_pages = 0;

    try {
        auto args = nlohmann::json::parse(arguments_json);
        if (args.contains("query") && args["query"].is_string()) {
            query = trim(args["query"].get<std::string>());
        }
        if (args.contains("limit") && args["limit"].is_number_integer()) {
            requested_limit = args["limit"].get<int>();
        }
        if (args.contains("fetch_pages") && args["fetch_pages"].is_number_integer()) {
            fetch_pages = std::clamp(args["fetch_pages"].get<int>(), 0, 5);
        }
    } catch (const std::exception& e) {
        return ToolResult{std::string("Web search failed: invalid JSON arguments: ") +
                              e.what(),
                          false};
    }

    if (query.empty()) {
        SearchError err{SearchError::Kind::Disabled,
                        "query is required (got empty string)", ""};
        ToolResult r{format_error_text(err, nullptr), false};
        r.summary = make_error_summary("", err);
        return r;
    }
    if (utf8_codepoint_count(query) > kMaxQueryCodepoints) {
        SearchError err{SearchError::Kind::Disabled,
                        "query exceeds 200 characters", ""};
        ToolResult r{format_error_text(err, nullptr), false};
        r.summary = make_error_summary(query, err);
        return r;
    }

    int hard_max = (std::max)(1, (std::min)(cfg->max_results, 10));
    int limit = requested_limit > 0 ? requested_limit : 5;
    if (limit < 1) limit = 1;
    if (limit > hard_max) limit = hard_max;

    NotifyFn notify = nullptr;
    if (ctx.stream) {
        notify = [&ctx](const std::string& m) { ctx.stream(m + "\n"); };
    }

    const auto started = std::chrono::steady_clock::now();
    const auto proxy_failures_before = network::proxy_auth_failure_count();
    const auto proxy_sign_ins_before = network::proxy_auth_resolution_count();
    auto out = router->search_with_fallback(query, limit, ctx.abort_flag, notify);
    bool proxy_sign_in_needed = std::holds_alternative<SearchError>(out) &&
        network::proxy_auth_failure_count() != proxy_failures_before;
    if (proxy_sign_in_needed) {
        // 代理要求登录:页面已弹出登录框时等用户填写,保存后重搜一次。
        // 没有页面(TUI / headless / 消息通道)时不等,直接把原因交给模型。
        if (const auto pending = network::pending_proxy_auth(); pending && pending->delivered) {
            if (notify) notify("Proxy " + pending->key + " requires sign-in; waiting for credentials");
            const auto previous = network::load_proxy_credential(pending->key);
            if (network::wait_for_proxy_credential(pending->key, previous, proxy_sign_ins_before,
                                                   kProxySignInWait, ctx.abort_flag)) {
                const auto retry_failures_before = network::proxy_auth_failure_count();
                out = router->search_with_fallback(query, limit, ctx.abort_flag, notify);
                proxy_sign_in_needed = std::holds_alternative<SearchError>(out) &&
                    network::proxy_auth_failure_count() != retry_failures_before;
            }
        }
    }
    // 360 返回了访问异常 / 人机验证页、这次又没有任何结果:在桌面版内置浏览器的后台页里
    // 打开同一个 360 搜索页静默读;后台页也被拦才显示给用户验证。其它来源有结果时不用浏览器。
    std::string so360_note;
    if (std::holds_alternative<SearchError>(out) && !(ctx.abort_flag && ctx.abort_flag->load()) &&
        std::get<SearchError>(out).so360_challenge) {
        const auto browser = current_so360_browser_search()(query, limit, ctx, notify);
        if (!browser.hits.empty()) {
            SearchResponse resp;
            resp.backend_name = "so360-browser";
            resp.hits = browser.hits;
            resp.duration_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count());
            out = std::move(resp);
        } else if (browser.attempted || !browser.error.empty()) {
            so360_note = "360 blocked the request, and reading it in the ACECode Desktop browser "
                         "did not work either (" + browser.error + "). A 360 human check can "
                         "only be completed by the user there; do not operate the 360 page with "
                         "browser tools.";
        } else {
            so360_note = "360 asked for a human check. It can only be completed in ACECode "
                         "Desktop, which opens the page in its built-in browser.";
        }
    }
    if (std::holds_alternative<SearchError>(out)) {
        const auto& err = std::get<SearchError>(out);
        std::string text = format_error_text(err, nullptr);
        if (!so360_note.empty()) text += "\n" + so360_note;
        if (proxy_sign_in_needed) {
            const auto pending = network::pending_proxy_auth();
            text += "\nThe network proxy";
            if (pending) text += " " + pending->key;
            text += " requires sign-in (HTTP 407";
            if (pending && !pending->offered.empty()) text += "; offers " + pending->offered;
            text += "). ACECode asked the user to sign in to the proxy; search again after they do.";
        }
        ToolResult r{std::move(text), false};
        r.summary = make_error_summary(query, err);
        return r;
    }
    const auto& resp = std::get<SearchResponse>(out);
    std::string text = format_results_markdown(query, resp);
    ToolSummary summary = make_success_summary(query, resp);
    // fetch_pages:顺手把前几条结果页的正文读下来,模型不用再开浏览器一页页点。
    if (fetch_pages > 0 && !resp.hits.empty() && !(ctx.abort_flag && ctx.abort_flag->load())) {
        if (notify) notify("Reading the top " + std::to_string((std::min)(fetch_pages, static_cast<int>(resp.hits.size()))) + " result pages");
        const auto pages = current_result_page_reader()(resp.hits, fetch_pages, ctx);
        const auto read = std::count_if(pages.begin(), pages.end(),
                                        [](const FetchedPage& page) { return !page.text.empty(); });
        text += format_fetched_pages(pages);
        summary.metrics.push_back({"pages", std::to_string(read) + "/" + std::to_string(pages.size())});
    }
    ToolResult r{std::move(text), true};
    r.summary = std::move(summary);
    return r;
}

} // namespace

std::string format_results_markdown(const std::string& query,
                                    const SearchResponse& resp) {
    std::ostringstream oss;
    oss << "Web search results for \"" << query << "\" (" << resp.backend_name
        << ", " << resp.hits.size() << " results):\n";
    int idx = 1;
    for (const auto& h : resp.hits) {
        std::string snippet = collapse_whitespace(h.snippet); // 双保险:折叠 newline
        oss << "\n" << idx << ". **" << h.title << "** \xE2\x80\x94 " << h.url;
        if (!h.backend_name.empty()) {
            oss << "\n   Backend: " << h.backend_name;
        }
        if (!h.source.empty()) oss << "\n   Source: " << h.source;
        if (!h.published_at.empty()) oss << "\n   Published: " << h.published_at;
        if (!snippet.empty()) {
            oss << "\n   " << snippet;
        }
        oss << "\n";
        ++idx;
    }
    if (!resp.warnings.empty()) {
        oss << "\nWarnings:\n";
        for (const auto& warning : resp.warnings) {
            oss << "- " << warning << "\n";
        }
    }
    return oss.str();
}

std::string format_error_text(const SearchError& err,
                              const SearchError* fallback_err) {
    std::ostringstream oss;
    oss << "Web search failed: " << error_kind_str(err.kind);
    if (!err.backend_name.empty()) {
        oss << " error from " << err.backend_name;
    }
    oss << ": " << err.message << ".";
    if (fallback_err) {
        oss << "\nTried fallback ";
        if (!fallback_err->backend_name.empty()) {
            oss << fallback_err->backend_name;
        }
        oss << ": " << fallback_err->message << ".";
    }
    return oss.str();
}

ToolImpl create_web_search_tool(BackendRouter& router,
                                 const WebSearchConfig& cfg) {
    ToolDef def;
    def.name = kToolName;
    def.description = "Search the web for current information, docs or errors. Returns links and snippets.";
    def.parameters = nlohmann::json({
        {"type", "object"},
        {"properties", {
            {"query", {
                {"type", "string"},
                {"maxLength", 200}
            }},
            {"limit", {
                {"type", "integer"},
                {"description", "Max results (default 5)"},
                {"minimum", 1},
                {"maximum", 10}
            }},
            {"fetch_pages", {
                {"type", "integer"},
                {"description", "Read top N pages too (default 0)"},
                {"minimum", 0},
                {"maximum", 5}
            }}
        }},
        {"required", nlohmann::json::array({"query"})}
    });
    auto router_ptr = &router;
    auto cfg_ptr = &cfg;
    auto exec = [router_ptr, cfg_ptr](const std::string& args_json,
                                       const ToolContext& ctx) -> ToolResult {
        return execute_search(args_json, ctx, router_ptr, cfg_ptr);
    };
    return ToolImpl{def, std::move(exec), /*is_read_only=*/true};
}

ToolImpl create_web_fetch_tool(PageHttpFetchFn fetch) {
    ToolDef def;
    def.name = "web_fetch";
    def.description = "Read one public HTTP(S) URL, including GitHub repos, issues and PRs. Returns an excerpt.";
    def.parameters = {
        {"type", "object"},
        {"properties", {{"url", {{"type", "string"}}}}},
        {"required", nlohmann::json::array({"url"})}
    };
    auto exec = [fetch = std::move(fetch)](const std::string& arguments, const ToolContext& ctx) -> ToolResult {
        const auto args = nlohmann::json::parse(arguments, nullptr, false);
        if (!args.contains("url") || !args["url"].is_string()) return {"Expected a public URL.", false};
        const auto url = trim(args["url"].get<std::string>());
        const auto page = read_public_page(url, ctx.abort_flag, fetch);
        if (ctx.abort_flag && ctx.abort_flag->load()) return {"aborted", false};
        if (page.text.empty()) return {"Could not read: " + page.error, false};
        std::string text = "Untrusted web content";
        if (!page.title.empty()) text += " - " + truncate(page.title, 120);
        ToolResult result{text + "\n" + page.text, true};
        ToolSummary summary;
        summary.icon = "R";
        summary.verb = "web_fetch";
        summary.object = truncate(url.substr(0, url.find_first_of("?#")), 80);
        result.summary = std::move(summary);
        return result;
    };
    return ToolImpl{std::move(def), std::move(exec), true};
}

} // namespace acecode::web_search
