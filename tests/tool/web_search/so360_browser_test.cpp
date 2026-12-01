// 覆盖 360 人机验证交给用户(src/adapters/tool/web_search/so360_browser.cpp 与
// domestic_backend 里的识别、web_search 工具的接线):
//   1. 360 访问异常 / 验证页与其它非结果页都计为「被拦」;
//   2. 浏览器页面状态 → 读结果 / 无结果 / 被拦 / 继续等;
//   3. 浏览器读回的结果页与 HTTP 路径同一套过滤;
//   4. 工具:没结果且 360 被拦时走浏览器路径,读回结果就当本次结果;没有桌面版时告诉模型原因。
// 浏览器路径本身(连接桌面版、建页、导航、轮询)用注入的桩函数替代,不依赖真实桌面版。

#include <gtest/gtest.h>

#include "tool/web_search/backend_router.hpp"
#include "tool/web_search/domestic_backend.hpp"
#include "tool/web_search/region_detector.hpp"
#include "tool/web_search/so360_browser.hpp"
#include "tool/web_search/web_search_tool.hpp"
#include "tool/agent_browser/cdp_client.hpp"
#include "config/config.hpp"

#include <atomic>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <memory>
#include <optional>
#include <iostream>
#include <string>

using namespace acecode;
using namespace acecode::web_search;
using Json = nlohmann::json;

namespace {

constexpr auto kResultsPage = R"HTML(
<title>query_360搜索</title>
<li class="res-list"><h3><a href="https://one.example/">First</a></h3><p class="res-desc">One</p></li>
<li class="res-list"><h3><a href="https://www.so.com/link?m=2" data-mdurl="https://two.example/">Second</a></h3></li>
<li class="res-list"><h3><a href="https://ONE.example/#dup">Duplicate</a></h3></li>)HTML";

// anysearch 一律 403(内网实测),360 返回 body 指定的页面。
DomesticFetchFn intranet_fetch(std::string so360_page) {
    return [so360_page](const std::string&, const std::string& body, int, auto) {
        return body.empty() ? HttpProbeResult{200, so360_page}
                            : HttpProbeResult{403, "<title>Forbidden</title>"};
    };
}

struct BrowserStubScope {
    explicit BrowserStubScope(So360BrowserSearchFn fn) { set_so360_browser_search_for_testing(std::move(fn)); }
    ~BrowserStubScope() { set_so360_browser_search_for_testing(nullptr); }
};

ToolResult run_domestic_tool(const std::string& so360_page) {
    WebSearchConfig cfg;
    cfg.backend = "domestic";
    BackendRouter router(cfg);
    router.register_backend(std::make_unique<DomesticBackend>(8000, intranet_fetch(so360_page)));
    router.resolve_active(Region::Cn);
    auto tool = create_web_search_tool(router, cfg);
    ToolContext ctx;
    return tool.execute(R"({"query": "query", "limit": 3})", ctx);
}

} // namespace

// 场景:内网实测 360 拦截率很高,返回 200 的「访问异常」页;也可能是验证页或网关提示页。
// 期望:三种都计入 so360_challenge_count(工具据此弹出浏览器);真正的结果页不计。
TEST(So360Challenge, AnomalyVerificationAndUnexpectedPagesAreCounted) {
    for (const char* page : {"<title>360搜索_访问异常</title>", "<title>安全验证</title>",
                             "<title>URL Blocked</title>",
                             "<title>query_360搜索</title><div>您的访问出现异常,请完成验证</div>"}) {
        SCOPED_TRACE(page);
        const auto before = so360_challenge_count();
        DomesticBackend backend(8000, intranet_fetch(page));
        auto outcome = backend.search("query", 2, nullptr);
        ASSERT_TRUE(std::holds_alternative<SearchError>(outcome));
        EXPECT_EQ(so360_challenge_count(), before + 1);
    }
    const auto before = so360_challenge_count();
    DomesticBackend results(8000, intranet_fetch(kResultsPage));
    EXPECT_TRUE(std::holds_alternative<SearchResponse>(results.search("query", 2, nullptr)));
    EXPECT_EQ(so360_challenge_count(), before);
}

// 场景:浏览器里(后台页或显示给用户的页)打开 360 页后每秒看一次状态。页面每次都是新建的。
// 期望:加载完且有结果条目 → 读(360 改写了地址里的搜索词也照读,不能因此当成被拦弹给用户);
// 结果页标题但没有条目 → 无结果;验证页、网关页、跳到别处 → 被拦;加载中 / 空白页 → 继续等。
TEST(So360Browser, PageStepDecisions) {
    EXPECT_EQ(so360_page_step({{"match", true}, {"ready", "complete"}, {"results", 5},
                               {"title", "query_360搜索"}}), So360PageStep::Read);
    EXPECT_EQ(so360_page_step({{"match", false}, {"ready", "complete"}, {"results", 5},
                               {"title", "Query_360搜索"}}), So360PageStep::Read);
    EXPECT_EQ(so360_page_step({{"match", true}, {"ready", "loading"}, {"results", 3}}),
              So360PageStep::Wait);
    EXPECT_EQ(so360_page_step({{"blank", true}, {"ready", "complete"}, {"results", 0}}),
              So360PageStep::Wait) << "导航还没开始时是空白页,不能当成被拦";
    EXPECT_EQ(so360_page_step({{"match", true}, {"ready", "complete"}, {"results", 0},
                               {"title", "query_360搜索"}}), So360PageStep::NoResults);
    EXPECT_EQ(so360_page_step({{"match", true}, {"ready", "complete"}, {"results", 0},
                               {"title", "360搜索_访问异常"}}), So360PageStep::Challenge);
    EXPECT_EQ(so360_page_step({{"match", true}, {"ready", "complete"}, {"results", 0},
                               {"title", "访问异常_360搜索"}}), So360PageStep::Challenge)
        << "验证页标题也可能以 _360搜索 结尾,不能当成没结果提前放弃";
    EXPECT_EQ(so360_page_step({{"match", false}, {"ready", "complete"}, {"results", 0},
                               {"title", "URL Blocked"}}), So360PageStep::Challenge)
        << "认不出的页面(网关页、跳到首页)也算被拦,交给用户看";
    EXPECT_EQ(so360_page_step(Json(nullptr)), So360PageStep::Wait);
}

// 场景:验证通过后从浏览器读回整页 HTML。
// 期望:与 HTTP 路径同一套过滤(so.com/link 包装地址用 data-mdurl、去重、限条数);
// 打开给用户的地址只能是我们拼的 360 搜索地址。
TEST(So360Browser, HitsFromHtmlAndSearchUrl) {
    const auto hits = so360_hits_from_html(kResultsPage, 5);
    ASSERT_EQ(hits.size(), 2u);
    EXPECT_EQ(hits[0].url, "https://one.example/");
    EXPECT_EQ(hits[1].url, "https://two.example/");
    EXPECT_EQ(hits[0].backend_name, "so360");
    EXPECT_EQ(so360_hits_from_html(kResultsPage, 1).size(), 1u);
    EXPECT_EQ(so360_search_url("a b&c"), "https://www.so.com/s?q=a%20b%26c");
}

// 场景:内网里 anysearch 403、360 回访问异常页,这次搜索没有任何结果;用户在桌面版内置
// 浏览器里完成了验证。
// 期望:工具走浏览器路径,把读回的结果当作本次结果返回(来源标 so360-browser)。
TEST(So360Browser, ToolUsesBrowserResultsAfterHumanCheck) {
    std::atomic<int> calls{0};
    BrowserStubScope scope([&calls](const std::string& query, int limit, const ToolContext&,
                                    const So360BrowserProgressFn&) {
        ++calls;
        EXPECT_EQ(query, "query");
        EXPECT_EQ(limit, 3);
        So360BrowserOutcome out;
        out.attempted = true;
        out.hits = so360_hits_from_html(kResultsPage, limit);
        return out;
    });
    const auto r = run_domestic_tool("<title>360搜索_访问异常</title>");
    EXPECT_TRUE(r.success) << r.output;
    EXPECT_EQ(calls.load(), 1);
    EXPECT_NE(r.output.find("so360-browser"), std::string::npos) << r.output;
    EXPECT_NE(r.output.find("https://one.example/"), std::string::npos) << r.output;
}

// 场景:同样被拦,但没有桌面版(网页远程 / TUI / headless),或用户没完成验证。
// 期望:不当成功;错误里告诉模型 360 要人机验证、要在桌面版里完成,或说明没完成的原因。
TEST(So360Browser, ToolExplainsWhenHumanCheckCannotHappen) {
    {
        BrowserStubScope scope([](const std::string&, int, const ToolContext&,
                                  const So360BrowserProgressFn&) { return So360BrowserOutcome{}; });
        const auto r = run_domestic_tool("<title>360搜索_访问异常</title>");
        EXPECT_FALSE(r.success);
        EXPECT_NE(r.output.find("can only be completed in ACECode Desktop"), std::string::npos) << r.output;
    }
    {
        BrowserStubScope scope([](const std::string&, int, const ToolContext&,
                                  const So360BrowserProgressFn&) {
            So360BrowserOutcome out;
            out.attempted = true;
            out.error = "the 360 human check was not completed within 3 minutes";
            return out;
        });
        const auto r = run_domestic_tool("<title>360搜索_访问异常</title>");
        EXPECT_FALSE(r.success);
        EXPECT_NE(r.output.find("not completed within 3 minutes"), std::string::npos) << r.output;
    }
}

// 场景:没有能回答问题的用户(headless、没有提问通道、goal 无人值守、提问策略为拒绝)。
// 期望:不连桌面版、不建页,立即返回原因 —— 以前这种情况 1 秒就失败,不能变成白等 3 分钟。
TEST(So360Browser, NoInteractiveUserSkipsBrowser) {
    ToolContext ctx;
    ctx.session_id = "unattended";
    const auto started = std::chrono::steady_clock::now();
    const auto out = so360_search_in_browser("query", 3, ctx, nullptr);
    EXPECT_FALSE(out.attempted);
    EXPECT_NE(out.error.find("no interactive user"), std::string::npos) << out.error;
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(1));

    ctx.ask_user_questions = [](const nlohmann::json&) { return nlohmann::json::object(); };
    ctx.goal_unattended_active = [] { return true; };
    EXPECT_FALSE(so360_search_in_browser("query", 3, ctx, nullptr).attempted);
}

// 场景:360 没被拦,只是别的来源失败(结果页里没有条目)。
// 期望:不弹浏览器(不打扰用户)。
TEST(So360Browser, NoBrowserWithoutChallenge) {
    std::atomic<int> calls{0};
    BrowserStubScope scope([&calls](const std::string&, int, const ToolContext&,
                                    const So360BrowserProgressFn&) {
        ++calls;
        return So360BrowserOutcome{};
    });
    const auto r = run_domestic_tool("<title>query_360搜索</title>");
    EXPECT_FALSE(r.success);
    EXPECT_EQ(calls.load(), 0);
}

namespace {

ToolContext live_context(const std::string& session) {
    ToolContext ctx;
    ctx.session_id = session;
    ctx.ask_user_questions = [](const nlohmann::json&) { return nlohmann::json::object(); };
    return ctx;
}

std::string watched_or(const char* fallback) {
    const char* session = std::getenv("ACECODE_SO360_WATCHED_SESSION");
    return session ? session : fallback;
}

struct PageUrlScope {
    explicit PageUrlScope(std::string url) {
        set_so360_page_url_for_testing([url](const std::string&) { return url; });
    }
    ~PageUrlScope() { set_so360_page_url_for_testing(nullptr); }
};

} // namespace

// 场景:真实的桌面版内置浏览器(默认跳过;设 ACECODE_SO360_BROWSER_LIVE=1 并让 USERPROFILE
// 指向正在运行的桌面版所用的配置目录;设了 ACECODE_SO360_WATCHED_SESSION 就用那个正开着的会话)。
// 期望:在后台页导航到 360 搜索页、读回结果,全程不显示给用户(shown=false、没有提示)。
// 回归:以前每次走到这一步右侧浏览器都会弹出来。
TEST(So360BrowserLive, ReadsResultsSilentlyThroughDesktopBrowser) {
    if (!std::getenv("ACECODE_SO360_BROWSER_LIVE")) GTEST_SKIP() << "needs a running ACECode Desktop";
    std::string progress;
    const auto out = so360_search_in_browser("python asyncio", 3,
        live_context(watched_or("so360-live-test")),
        [&progress](const std::string& message) { progress = message; });
    EXPECT_TRUE(out.attempted) << out.error;
    ASSERT_FALSE(out.hits.empty()) << out.error;
    EXPECT_EQ(out.hits[0].backend_name, "so360");
    EXPECT_FALSE(out.shown);
    EXPECT_TRUE(progress.empty()) << progress;
    std::cout << "first hit: " << out.hits[0].url << std::endl;
}

// 场景:后台页也被拦(用 360 首页模拟:加载完了却不是结果页),会话没人在看。
// 期望:另开一页显示给用户(shown=true、有提示),页面加载完 10 秒没人看到就不再等(不会对着
// 没人看的页面等 3 分钟),页面留着给用户回来时处理,并告诉模型。
TEST(So360BrowserLive, BlockedPageIsLeftOpenWhenNobodyWatches) {
    if (!std::getenv("ACECODE_SO360_BROWSER_LIVE")) GTEST_SKIP() << "needs a running ACECode Desktop";
    PageUrlScope url("https://www.so.com/");
    std::string progress;
    const auto started = std::chrono::steady_clock::now();
    const auto out = so360_search_in_browser("python asyncio", 3, live_context("nobody-watching"),
        [&progress](const std::string& message) { progress = message; });
    EXPECT_TRUE(out.shown) << out.error;
    EXPECT_FALSE(progress.empty());
    EXPECT_NE(out.error.find("nobody has looked at it"), std::string::npos) << out.error;
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(70));
}

// 场景:后台页被拦,用户正开着这个会话(ACECODE_SO360_WATCHED_SESSION)。
// 期望:页面显示在右侧浏览器、被看到,于是一直等用户;45 秒后中止回合,结果是 aborted
// 而不是「没人看到」。
TEST(So360BrowserLive, BlockedPageWaitsForTheWatchingUser) {
    const char* session = std::getenv("ACECODE_SO360_WATCHED_SESSION");
    if (!std::getenv("ACECODE_SO360_BROWSER_LIVE") || !session) {
        GTEST_SKIP() << "needs a running ACECode Desktop with that session open";
    }
    PageUrlScope url("https://www.so.com/");
    std::atomic<bool> abort{false};
    auto ctx = live_context(session);
    ctx.abort_flag = &abort;
    std::thread stopper([&abort] {
        std::this_thread::sleep_for(std::chrono::seconds(45));
        abort = true;
    });
    const auto out = so360_search_in_browser("python asyncio", 3, ctx, nullptr);
    stopper.join();
    EXPECT_TRUE(out.shown) << out.error;
    EXPECT_EQ(out.error, "aborted");
}

namespace {

// 按会话身份建页、导航到真实的 360 搜索页,看页面加载完后 seconds 秒内是否出现过 visible。
// about:blank 在桌面版里本来就不显示,必须导航到真实页面才说明问题。
bool page_seen_after_load(const std::string& owner, int seconds, bool background = false) {
    acecode::agent_browser::AgentBrowserCdpClient client;
    std::string error;
    EXPECT_TRUE(client.connect(std::chrono::seconds(3), nullptr, error)) << error;
    client.set_owner({{"session_id", owner}, {"root_session_id", owner}});
    EXPECT_TRUE(client.create_page(std::chrono::seconds(15), nullptr, error, background)) << error;
    client.command("Page.navigate", {{"url", so360_search_url("ACECode")}},
                   std::chrono::seconds(15), nullptr, error);
    EXPECT_TRUE(error.empty()) << error;
    std::optional<std::chrono::steady_clock::time_point> loaded;
    std::string last;
    bool seen = false;
    const auto started = std::chrono::steady_clock::now();
    while (!seen && std::chrono::steady_clock::now() - started < std::chrono::seconds(60) &&
           (!loaded || std::chrono::steady_clock::now() - *loaded < std::chrono::seconds(seconds))) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        error.clear();
        const auto response = client.command("Runtime.evaluate",
            {{"expression", "JSON.stringify([document.readyState, location.href, document.visibilityState])"},
             {"returnByValue", true}},
            std::chrono::seconds(15), nullptr, error);
        if (!error.empty()) continue;
        const auto text = response.value("result", nlohmann::json::object()).value("value", std::string{});
        const auto state = nlohmann::json::parse(text, nullptr, false);
        if (!state.is_array() || state.size() != 3) continue;
        if (!loaded && state[0] == "complete" && state[1] != "about:blank") loaded = std::chrono::steady_clock::now();
        seen = loaded && state[2] == "visible";
        if (text != last) std::cout << owner << ": " << text << std::endl;
        last = text;
    }
    EXPECT_TRUE(loaded.has_value()) << "page never loaded";
    client.close_page(std::chrono::seconds(15), nullptr, error);
    return seen;
}

} // namespace

// 场景:同一个桌面版里,给一个没人在看的会话建页(用户没打开这个会话)。
// 期望:页面加载完后一直是 hidden —— 浏览器路径据此在 10 秒后放弃等待,
// 不会对着没人看的页面等 3 分钟。
TEST(So360BrowserLive, UnwatchedPageStaysHidden) {
    if (!std::getenv("ACECODE_SO360_BROWSER_LIVE")) GTEST_SKIP() << "needs a running ACECode Desktop";
    EXPECT_FALSE(page_seen_after_load("nobody-watching", 3));
}

// 场景:用户正开着这个会话(ACECODE_SO360_WATCHED_SESSION 指向桌面版里打开着的会话 id)。
// 期望:页面加载完后在右侧浏览器里显示、报 visible —— 否则用户看着页面时也会被
// 判成「没人看」而放弃,这是这个功能要服务的场景。
TEST(So360BrowserLive, WatchedPageBecomesVisible) {
    const char* session = std::getenv("ACECODE_SO360_WATCHED_SESSION");
    if (!std::getenv("ACECODE_SO360_BROWSER_LIVE") || !session) {
        GTEST_SKIP() << "needs a running ACECode Desktop with that session open";
    }
    EXPECT_TRUE(page_seen_after_load(session, 10));
}

// 场景:用户正开着这个会话,网页搜索在这个会话名下建后台页。
// 期望:后台页加载完后一直是 hidden(不进页签、不切到前台)—— 静默读的前提。
TEST(So360BrowserLive, BackgroundPageStaysHiddenInTheWatchedSession) {
    const char* session = std::getenv("ACECODE_SO360_WATCHED_SESSION");
    if (!std::getenv("ACECODE_SO360_BROWSER_LIVE") || !session) {
        GTEST_SKIP() << "needs a running ACECode Desktop with that session open";
    }
    EXPECT_FALSE(page_seen_after_load(session, 5, true));
}
