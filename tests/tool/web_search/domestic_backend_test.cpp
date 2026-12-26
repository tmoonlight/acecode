#include "tool/web_search/domestic_backend.hpp"

#include "network/proxy_auth.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace acecode;
using namespace acecode::web_search;

namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

std::string results(const Json& items) {
    return Json{{"code", 0}, {"data", {{"results", items}}}}.dump();
}

// 真实结果页裁剪出来的夹具(tests/fixtures/web_search/)。
std::string fixture(const char* name) {
    const auto path = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
                      "fixtures" / "web_search" / name;
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    EXPECT_FALSE(text.str().empty()) << path;
    return text.str();
}

constexpr auto kPage = R"HTML(
<a href="https://menu.example/">Menu</a>
<script>const example = '<li class="res-list"><h3><a href="https://script/">X</a></h3></li>';</script>
<li class="res-list"><div class="g-mohe"><h3><a href="https://card/">Card</a></h3></div></li>
<li class="res-list"><h3><a href="https://WWW.SO.COM:443/link?m=1">Wrapper</a></h3></li>
<li class="res-list"><h3><a href="javascript:void(0)">Invalid</a></h3></li>
<li class="res-list"><h3><a href="https://ONE.example/#top">Duplicate</a></h3></li>
<li class='res-list result'><h3><a href='https://www.so.com/link?m=2'
 data-mdurl = 'https://two.example/?a=1&amp;b=2'><em>办事</em>指南</a></h3>
 <div class="res-comm-con">公共 <em>服务</em></div></li>
<li class="res-list"><h3><a href=https://three.example/>Third</a></h3>
 <p class="res-desc">Final snippet</p></li>)HTML";

std::string engine_of(const std::string& url) {
    if (url.find("anysearch.com") != std::string::npos) return "anysearch";
    if (url.find("baidu.com") != std::string::npos) return "baidu";
    if (url.find("sogou.com") != std::string::npos) return "sogou";
    if (url.find("so.com") != std::string::npos) return "so360";
    if (url.find("bing.com") != std::string::npos) return "bing";
    return "unknown";
}

// 假网络:按来源返回预设页面;hang 里的来源一直挂着,直到传进来的中止标志置位或到它的超时。
// 各来源在不同线程上同时请求,记录要加锁。
struct FakeWeb {
    std::map<std::string, HttpProbeResult> pages;
    std::set<std::string> hang;
    std::mutex mu;
    std::vector<std::string> urls;
    std::vector<std::string> bodies;
    int in_flight = 0;
    int max_in_flight = 0;
    bool saw_stop = false;
};

DomesticFetchFn fake(std::shared_ptr<FakeWeb> web) {
    return [web](const std::string& url, const std::string& body, int timeout_ms,
                 const std::atomic<bool>* abort) {
        EXPECT_GT(timeout_ms, 0);
        const auto engine = engine_of(url);
        {
            std::lock_guard<std::mutex> lk(web->mu);
            web->urls.push_back(url);
            web->bodies.push_back(body);
            web->max_in_flight = (std::max)(web->max_in_flight, ++web->in_flight);
        }
        if (web->hang.count(engine)) {
            const auto give_up = Clock::now() + std::chrono::milliseconds((std::min)(timeout_ms, 10000));
            while (!(abort && abort->load()) && Clock::now() < give_up) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        std::lock_guard<std::mutex> lk(web->mu);
        --web->in_flight;
        if (web->hang.count(engine)) {
            web->saw_stop = abort && abort->load();
            return HttpProbeResult{0, {}, "Callback aborted"};
        }
        const auto page = web->pages.find(engine);
        return page == web->pages.end() ? HttpProbeResult{0, {}, "Could not resolve host"}
                                        : page->second;
    };
}

std::vector<std::string> backends_of(const std::vector<SearchHit>& hits) {
    std::vector<std::string> names;
    for (const auto& hit : hits) names.push_back(hit.backend_name);
    return names;
}

} // namespace

// 场景:国内线路一次搜索,五个来源都正常(百度、搜狗、必应用真实结果页裁剪的夹具)。
// 期望:五家同时发出(地址、POST 体正确,必应带 ensearch=1 国际版);结果按 AnySearch →
// 百度 → 搜狗 → 360 轮流各取一条、按地址去重(AnySearch 第二条与百度第一条同址被跳过);
// 前四家凑够条数时必应一条也不用;部分来源的问题不进 warnings(不给模型添噪音)。
TEST(DomesticSearch, SendsEveryEngineAtOnceAndMergesInTurn) {
    auto web = std::make_shared<FakeWeb>();
    web->pages["anysearch"] = HttpProbeResult{200, results({
        {{"title", "  中文  "}, {"url", "https://a1.example/"}},
        {{"title", "Docs"}, {"url", "https://docs.python.org/zh-cn/3/library/asyncio.html"}},
    })};
    web->pages["baidu"] = HttpProbeResult{200, fixture("baidu_results.html")};
    web->pages["sogou"] = HttpProbeResult{200, fixture("sogou_results.html")};
    web->pages["so360"] = HttpProbeResult{200, kPage};
    web->pages["bing"] = HttpProbeResult{200, fixture("bing_international_results.html")};
    DomesticBackend backend(8000, fake(web));

    const std::string query = "中 & x";
    auto outcome = backend.search(query, 7, nullptr);
    ASSERT_TRUE(std::holds_alternative<SearchResponse>(outcome)) << std::get<SearchError>(outcome).message;
    const auto& response = std::get<SearchResponse>(outcome);

    std::set<std::string> urls(web->urls.begin(), web->urls.end());
    EXPECT_EQ(urls, (std::set<std::string>{
        "https://api.anysearch.com/v1/search",
        "https://www.baidu.com/s?wd=%E4%B8%AD%20%26%20x&ie=utf-8",
        "https://www.sogou.com/web?query=%E4%B8%AD%20%26%20x",
        "https://www.so.com/s?q=%E4%B8%AD%20%26%20x",
        "https://cn.bing.com/search?q=%E4%B8%AD%20%26%20x&ensearch=1",
    }));
    EXPECT_GE(web->max_in_flight, 3) << "各来源要同时请求,不能一家等一家";
    for (std::size_t i = 0; i < web->urls.size(); ++i) {
        if (engine_of(web->urls[i]) != "anysearch") {
            EXPECT_TRUE(web->bodies[i].empty());
            continue;
        }
        const Json expected{{"query", query}, {"zone", "cn"}, {"language", "zh-CN"}, {"max_results", 7}};
        EXPECT_EQ(Json::parse(web->bodies[i]), expected);
    }

    const auto& hits = response.hits;
    ASSERT_EQ(hits.size(), 7u);
    EXPECT_EQ(backends_of(hits), (std::vector<std::string>{
        "anysearch", "baidu", "sogou", "so360", "baidu", "sogou", "so360"}));
    EXPECT_EQ(hits[0].title, "中文");
    EXPECT_EQ(hits[1].url, "https://docs.python.org/zh-cn/3/library/asyncio.html");
    EXPECT_EQ(hits[2].url, "https://blog.csdn.net/huozhe01/article/details/161623078");
    EXPECT_EQ(hits[3].url, "https://ONE.example/#top");
    EXPECT_EQ(hits[4].url, "https://developer.aliyun.com/article/1709841");
    EXPECT_EQ(hits[5].url, "https://developer.aliyun.com/article/1704951");
    EXPECT_EQ(hits[6].url, "https://two.example/?a=1&b=2");
    EXPECT_EQ(hits[6].title, "办事指南") << "<em> 高亮两边不能插空格,中文词会被拆开";
    EXPECT_EQ(hits[6].snippet, "公共 服务");
    EXPECT_TRUE(response.warnings.empty());
}

// 场景:内网里四个主要来源都出了问题(连不上、百度安全验证页、网关 403、360 访问异常页),
// 另一次只有 AnySearch 给了一条。
// 期望:必应补位,结果来自必应且是解出来的真实地址(不是 bing.com/ck 跳转链);主要来源的结果
// 永远排在必应前面;验证状态按来源分开。
TEST(DomesticSearch, BingOnlyFillsWhatOthersCannot) {
    auto web = std::make_shared<FakeWeb>();
    web->pages["baidu"] = HttpProbeResult{200, fixture("baidu_verification.html")};
    web->pages["sogou"] = HttpProbeResult{403, "<title>URL Blocked</title>", "", "Gateway"};
    web->pages["so360"] = HttpProbeResult{200, "<title>360搜索_访问异常</title>"};
    web->pages["bing"] = HttpProbeResult{200, fixture("bing_international_results.html")};
    DomesticBackend backend(8000, fake(web));
    auto outcome = backend.search("query", 3, nullptr);
    ASSERT_TRUE(std::holds_alternative<SearchResponse>(outcome)) << std::get<SearchError>(outcome).message;
    const auto& hits = std::get<SearchResponse>(outcome).hits;
    ASSERT_FALSE(hits.empty());
    for (const auto& hit : hits) {
        EXPECT_EQ(hit.backend_name, "bing");
        EXPECT_EQ(hit.url.rfind("http", 0), 0u) << hit.url;
        EXPECT_EQ(hit.url.find("bing.com/ck/"), std::string::npos) << hit.url;
    }
    EXPECT_TRUE(backend.health.paused("so360"));
    EXPECT_TRUE(backend.health.paused("baidu"));
    EXPECT_FALSE(backend.health.paused("bing"));

    web->pages["anysearch"] = HttpProbeResult{200, results({{{"title", "Only"}, {"url", "https://only.example/"}}})};
    DomesticBackend partly(8000, fake(web));
    auto mixed = partly.search("query", 3, nullptr);
    ASSERT_TRUE(std::holds_alternative<SearchResponse>(mixed));
    const auto& mixed_hits = std::get<SearchResponse>(mixed).hits;
    ASSERT_GE(mixed_hits.size(), 2u);
    EXPECT_EQ(mixed_hits[0].backend_name, "anysearch");
    EXPECT_EQ(mixed_hits[1].backend_name, "bing");
}

// 场景:五个来源全部失败,其中 AnySearch 的响应正文与网络层错误原文里带着凭据字样。
// 期望:返回错误,逐个列出每家的原因(内网排查看这一条就知道各家怎么了);不泄露响应正文和
// 网络层错误原文(Server / Via 是有意给出的诊断,不在此列)。
TEST(DomesticSearch, AllFailedNamesEverySourceWithoutLeakingBodies) {
    auto web = std::make_shared<FakeWeb>();
    web->pages["anysearch"] = HttpProbeResult{429, "credential-sentinel", "secret-diagnostic"};
    web->pages["baidu"] = HttpProbeResult{200, fixture("baidu_verification.html")};
    web->pages["so360"] = HttpProbeResult{200, "<title>query_360搜索</title>"};
    web->pages["bing"] = HttpProbeResult{200, "<title>Bing</title>"};
    DomesticBackend backend(8000, fake(web));
    auto outcome = backend.search("query", 5, nullptr);
    ASSERT_TRUE(std::holds_alternative<SearchError>(outcome));
    const auto message = std::get<SearchError>(outcome).message;
    EXPECT_NE(message.find("anysearch: HTTP 429"), std::string::npos) << message;
    EXPECT_NE(message.find("baidu: verification required"), std::string::npos) << message;
    EXPECT_NE(message.find("sogou: request failed"), std::string::npos) << message;
    EXPECT_NE(message.find("so360: no organic results found"), std::string::npos) << message;
    EXPECT_NE(message.find("bing: no results"), std::string::npos) << message;
    EXPECT_EQ(message.find("credential"), std::string::npos) << message;
    EXPECT_EQ(message.find("secret"), std::string::npos) << message;
}

// 场景:内网实测 360 第一轮有结果,之后返回 200 但没有结果(日志只写了 "no organic results
// found",看不出是谁的页面)。这次所有来源都被同一个网关拦下。
// 期望:不是 360 结果页的页面按 "unexpected page" 报出标题与 Server / Via;403 也带上页面标题,
// 便于判断是不是公司网关拦截。
TEST(DomesticSearch, UnexpectedPagesNameTheirSource) {
    auto web = std::make_shared<FakeWeb>();
    const HttpProbeResult notice{200, "<title>McAfee Web Gateway - Notification</title>", "", "McAfee Web Gateway"};
    web->pages["anysearch"] = HttpProbeResult{403, "<title>URL Blocked</title>", "", "McAfee Web Gateway"};
    web->pages["baidu"] = notice;
    web->pages["sogou"] = notice;
    web->pages["so360"] = notice;
    web->pages["bing"] = notice;
    DomesticBackend gateway(8000, fake(web));
    auto outcome = gateway.search("query", 2, nullptr);
    ASSERT_TRUE(std::holds_alternative<SearchError>(outcome));
    const auto message = std::get<SearchError>(outcome).message;
    EXPECT_NE(message.find("anysearch: HTTP 403"), std::string::npos) << message;
    EXPECT_NE(message.find("URL Blocked"), std::string::npos) << message;
    EXPECT_NE(message.find("so360: unexpected page"), std::string::npos) << message;
    EXPECT_NE(message.find("McAfee Web Gateway - Notification"), std::string::npos) << message;
}

// 场景:搜狗卡住不回(内网常见:防火墙丢包,要等到超时),其它几家很快凑够了条数。
// 期望:凑够后最多再等约 1 秒就返回,不等满 8 秒超时;卡住的请求收到中止标志后结束。
TEST(DomesticSearch, StopsWaitingOnceEnoughResultsArrived) {
    auto web = std::make_shared<FakeWeb>();
    web->pages["anysearch"] = HttpProbeResult{200, results({{{"title", "A"}, {"url", "https://a.example/"}}})};
    web->pages["baidu"] = HttpProbeResult{200, fixture("baidu_results.html")};
    web->pages["so360"] = HttpProbeResult{200, kPage};
    web->hang = {"sogou", "bing"};
    DomesticBackend backend(8000, fake(web));
    const auto started = Clock::now();
    auto outcome = backend.search("query", 3, nullptr);
    const auto elapsed = Clock::now() - started;
    ASSERT_TRUE(std::holds_alternative<SearchResponse>(outcome));
    EXPECT_EQ(std::get<SearchResponse>(outcome).hits.size(), 3u);
    EXPECT_LT(elapsed, std::chrono::seconds(3));
    EXPECT_TRUE(web->saw_stop);
}

// 场景:用户在搜索前就按了停止;另一次在请求挂着时按停止。
// 期望:前者一个请求都不发;后者很快返回 aborted,挂着的请求跟着结束。
TEST(DomesticSearch, CancellationStopsRequests) {
    auto web = std::make_shared<FakeWeb>();
    std::atomic<bool> abort{true};
    DomesticBackend backend(8000, fake(web));
    auto before = backend.search("query", 2, &abort);
    ASSERT_TRUE(std::holds_alternative<SearchError>(before));
    EXPECT_EQ(std::get<SearchError>(before).message, "aborted");
    EXPECT_TRUE(web->urls.empty());

    web->hang = {"anysearch", "baidu", "sogou", "so360", "bing"};
    abort.store(false);
    auto stopper = std::async(std::launch::async, [&abort] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        abort.store(true);
    });
    const auto started = Clock::now();
    auto during = backend.search("query", 2, &abort);
    stopper.get();
    ASSERT_TRUE(std::holds_alternative<SearchError>(during));
    EXPECT_EQ(std::get<SearchError>(during).message, "aborted");
    EXPECT_LT(Clock::now() - started, std::chrono::seconds(3));
}

// 场景:代理地址带着用户保存的登录账号(Windows 凭据管理器)。
// 期望:先只发一个请求,回来后才并发其余几家(同一个账号不能同时发五遍:密码错了会被连续
// 拒绝、锁住域账号);这一个请求被代理 407 拒绝时其余几家不再发,直接返回错误。
TEST(DomesticSearch, SavedProxySignInSendsOneRequestFirst) {
    auto web = std::make_shared<FakeWeb>();
    web->pages["anysearch"] = HttpProbeResult{200, results({{{"title", "A"}, {"url", "https://a.example/"}}})};
    web->pages["so360"] = HttpProbeResult{200, kPage};
    DomesticBackend backend(8000, fake(web), [](const std::string&) { return true; });
    auto outcome = backend.search("query", 2, nullptr);
    ASSERT_TRUE(std::holds_alternative<SearchResponse>(outcome));
    ASSERT_EQ(web->urls.size(), 5u);
    EXPECT_EQ(engine_of(web->urls[0]), "anysearch");

    network::reset_proxy_auth_state_for_testing();
    auto rejected = std::make_shared<FakeWeb>();
    auto inner = fake(rejected);
    DomesticBackend refused(8000, [inner](const std::string& url, const std::string& body, int timeout,
                                          const std::atomic<bool>* abort) {
        // 模拟代理拒绝:请求层识别出 407 后登记一次(不删凭据,测试不碰真实凭据存储)。
        network::report_proxy_auth_required("http://proxy.test:8080", url, false);
        return inner(url, body, timeout, abort);
    }, [](const std::string&) { return true; });
    auto refused_outcome = refused.search("query", 2, nullptr);
    network::reset_proxy_auth_state_for_testing();
    ASSERT_TRUE(std::holds_alternative<SearchError>(refused_outcome));
    EXPECT_EQ(rejected->urls.size(), 1u) << "代理拒绝了保存的账号,其余来源不能再发";
}

// 场景:代理带着保存的登录账号,先单独发的那个请求(AnySearch)卡住不回,也没被代理拒绝。
// 期望:它最多用一半时间;到点后其余几家照常发出、拿到结果,不能因为它卡住整次搜索失败。
TEST(DomesticSearch, HangingFirstRequestStillLeavesTimeForOthers) {
    auto web = std::make_shared<FakeWeb>();
    web->pages["baidu"] = HttpProbeResult{200, fixture("baidu_results.html")};
    web->pages["so360"] = HttpProbeResult{200, kPage};
    web->hang = {"anysearch"};
    DomesticBackend backend(2000, fake(web), [](const std::string&) { return true; });
    const auto started = Clock::now();
    auto outcome = backend.search("query", 3, nullptr);
    ASSERT_TRUE(std::holds_alternative<SearchResponse>(outcome)) << std::get<SearchError>(outcome).message;
    EXPECT_EQ(std::get<SearchResponse>(outcome).hits.size(), 3u);
    EXPECT_EQ(web->urls.size(), 5u);
    EXPECT_LT(Clock::now() - started, std::chrono::milliseconds(2500));
}

// 场景:四个主要来源里三个很快失败、一个(搜狗)卡住,补位的必应很快给够了条数。
// 期望:不等满超时(8 秒),必应凑够后最多再等约 3 秒就用必应的结果返回。
TEST(DomesticSearch, FillerAloneStopsWaitingAfterLongerGrace) {
    auto web = std::make_shared<FakeWeb>();
    web->pages["baidu"] = HttpProbeResult{200, fixture("baidu_verification.html")};
    web->pages["so360"] = HttpProbeResult{200, "<title>360搜索_访问异常</title>"};
    web->pages["bing"] = HttpProbeResult{200, fixture("bing_international_results.html")};
    web->hang = {"sogou"};
    DomesticBackend backend(8000, fake(web));
    const auto started = Clock::now();
    auto outcome = backend.search("query", 2, nullptr);
    const auto elapsed = Clock::now() - started;
    ASSERT_TRUE(std::holds_alternative<SearchResponse>(outcome)) << std::get<SearchError>(outcome).message;
    EXPECT_EQ(std::get<SearchResponse>(outcome).hits.size(), 2u);
    EXPECT_GE(elapsed, std::chrono::milliseconds(2500)) << "只有补位结果时要多给主要来源一点时间";
    EXPECT_LT(elapsed, std::chrono::milliseconds(5000));
}

// 场景:真实网络(默认跳过;设 ACECODE_DOMESTIC_SEARCH_LIVE=1,可用 ACECODE_DOMESTIC_SEARCH_QUERY
// 换搜索词)。真搜一次国内线路,取 10 条。
// 期望:有结果,且不止一家贡献了结果;打印每条的来源和地址,人工看各家是否都在工作。
TEST(DomesticSearchLive, SeveralSourcesContribute) {
    if (!std::getenv("ACECODE_DOMESTIC_SEARCH_LIVE")) GTEST_SKIP() << "needs network access";
    const char* query = std::getenv("ACECODE_DOMESTIC_SEARCH_QUERY");
    DomesticBackend backend(8000);
    auto outcome = backend.search(query ? query : "python asyncio 教程", 10, nullptr);
    ASSERT_TRUE(std::holds_alternative<SearchResponse>(outcome)) << std::get<SearchError>(outcome).message;
    const auto& response = std::get<SearchResponse>(outcome);
    std::set<std::string> sources;
    for (const auto& hit : response.hits) {
        sources.insert(hit.backend_name);
        std::cout << "[" << hit.backend_name << "] " << hit.title << "\n    " << hit.url << "\n";
    }
    std::cout << response.duration_ms << " ms\n";
    EXPECT_GE(sources.size(), 2u);
}

TEST(DomesticSearch, SkipsOnlyPausedEnginesIncludingSavedProxyLead) {
    auto web = std::make_shared<FakeWeb>();
    web->pages["so360"] = HttpProbeResult{200, "<title>安全验证</title>"};
    web->pages["anysearch"] = HttpProbeResult{429, "", "", "", 120};
    web->pages["baidu"] = HttpProbeResult{200, fixture("baidu_results.html")};
    DomesticBackend backend(8000, fake(web), [](const std::string&) { return true; });
    ASSERT_TRUE(std::holds_alternative<SearchResponse>(backend.search("q", 3, nullptr)));
    EXPECT_EQ(web->urls.size(), 5u);
    web->urls.clear();
    ASSERT_TRUE(std::holds_alternative<SearchResponse>(backend.search("q", 3, nullptr)));
    EXPECT_EQ(web->urls.size(), 3u);
    EXPECT_EQ(engine_of(web->urls.front()), "baidu");
    ASSERT_TRUE(backend.health.paused("anysearch"));
    EXPECT_GT(backend.health.paused("anysearch")->retry_after_seconds, 110);
    const auto paused = backend.health.paused("so360");
    ASSERT_TRUE(paused);
    EXPECT_FALSE(paused->so360_challenge);
}

TEST(DomesticSearch, EmptyResultsDoNotPauseAWorkingSource) {
    auto web = std::make_shared<FakeWeb>();
    web->pages["anysearch"] = HttpProbeResult{200, results(Json::array())};
    web->pages["so360"] = HttpProbeResult{200, "<title>query_360搜索</title>"};
    DomesticBackend backend(8000, fake(web));
    for (int i = 0; i < 2; ++i) {
        EXPECT_TRUE(std::holds_alternative<SearchError>(backend.search("rare", 3, nullptr)));
    }
    EXPECT_FALSE(backend.health.paused("anysearch"));
    EXPECT_FALSE(backend.health.paused("so360"));
    EXPECT_TRUE(backend.health.paused("baidu"));
    web->pages["so360"] = HttpProbeResult{200, kPage};
    EXPECT_TRUE(std::holds_alternative<SearchResponse>(backend.search("common", 3, nullptr)));
}
