// 覆盖 src/tool/web_search/web_search_tool.{hpp,cpp}。
//
// 重点是工具层的:
//   - JSON 入参解析(query 必选,limit 可选)
//   - query 为空 → SearchError{Disabled},不走 router
//   - limit 超过配置 max_results → 静默 clamp
//   - markdown 输出格式:标题 / URL / snippet 折行
//   - 失败文本格式
//   - ToolSummary 字段(成功 metrics 含 results/backend/time;失败含 failed/err)
//
// 通过 mock backend(已在 backend_router_test 验证过 router 行为)注入受控
// 响应,避开真实网络。

#include <gtest/gtest.h>

#include "tool/web_search/web_search_tool.hpp"
#include "tool/web_search/backend_router.hpp"
#include "tool/web_search/region_detector.hpp"
#include "config/config.hpp"
#include "utils/state_file.hpp"
#include "network/proxy_auth.hpp"

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <chrono>
#include <optional>

namespace fs = std::filesystem;

using namespace acecode;
using namespace acecode::web_search;

namespace {

class MockBackend : public WebSearchBackend {
public:
    MockBackend(std::string n, std::variant<SearchResponse, SearchError> r)
        : name_(std::move(n)), resp_(std::move(r)) {}
    std::string name() const override { return name_; }
    bool requires_api_key() const override { return false; }
    std::variant<SearchResponse, SearchError>
    search(std::string_view, int limit_in,
           const std::atomic<bool>*) override {
        last_limit = limit_in;
        return resp_;
    }
    std::string name_;
    std::variant<SearchResponse, SearchError> resp_;
    int last_limit = -1;
};

class WebSearchToolTest : public ::testing::Test {
protected:
    void SetUp() override {
        auto tmp = fs::temp_directory_path() /
                   ("acecode_ws_tool_test_" + std::to_string(std::rand()));
        fs::create_directories(tmp);
        path_ = (tmp / "state.json").string();
        set_state_file_path_for_test(path_);
    }
    void TearDown() override {
        set_state_file_path_for_test("");
        std::error_code ec;
        fs::remove_all(fs::path(path_).parent_path(), ec);
    }
    std::string path_;
};

SearchResponse make_resp(const std::string& backend, std::size_t n) {
    SearchResponse r;
    r.backend_name = backend;
    r.duration_ms = 1230;
    for (std::size_t i = 0; i < n; ++i) {
        r.hits.push_back({"title-" + std::to_string(i),
                          "https://example.com/" + std::to_string(i),
                          "snippet line " + std::to_string(i)});
    }
    return r;
}

} // namespace

// 场景:成功调用 → markdown 文本 + ToolSummary metrics
TEST_F(WebSearchToolTest, SuccessfulCallProducesMarkdownAndSummary) {
    WebSearchConfig cfg;
    cfg.backend = "duckduckgo";
    BackendRouter router(cfg);
    auto mock = std::make_unique<MockBackend>("duckduckgo", make_resp("duckduckgo", 3));
    router.register_backend(std::move(mock));
    router.register_backend(std::make_unique<MockBackend>(
        "bing_cn", SearchError{SearchError::Kind::Network, "n/a", "bing_cn"}));
    router.resolve_active(Region::Global);

    auto tool = create_web_search_tool(router, cfg);
    ToolContext ctx;
    auto r = tool.execute(R"({"query": "rust async"})", ctx);

    EXPECT_TRUE(r.success);
    EXPECT_NE(r.output.find("Web search results for \"rust async\""), std::string::npos);
    EXPECT_NE(r.output.find("(duckduckgo, 3 results)"), std::string::npos);
    EXPECT_NE(r.output.find("**title-0**"), std::string::npos);
    EXPECT_NE(r.output.find("https://example.com/0"), std::string::npos);

    ASSERT_TRUE(r.summary.has_value());
    EXPECT_EQ(r.summary->verb, "web_search");
    EXPECT_EQ(r.summary->object, "\"rust async\"");
    bool found_results = false, found_backend = false;
    for (const auto& [k, v] : r.summary->metrics) {
        if (k == "results") { EXPECT_EQ(v, "3"); found_results = true; }
        if (k == "backend") { EXPECT_EQ(v, "duckduckgo"); found_backend = true; }
    }
    EXPECT_TRUE(found_results);
    EXPECT_TRUE(found_backend);
}

TEST_F(WebSearchToolTest, DefaultParallelOutputNeverContainsRegisteredBing) {
    WebSearchConfig cfg;
    BackendRouter router(cfg);
    auto rss_response = make_resp("rss", 1);
    rss_response.hits[0].url = "https://rss.example/item";
    auto ddg_response = make_resp("duckduckgo", 1);
    ddg_response.hits[0].url = "https://ddg.example/item";
    auto bing_response = make_resp("bing_cn", 1);
    bing_response.hits[0].url = "https://bing.example/item";

    router.register_backend(std::make_unique<MockBackend>(
        "rss", std::move(rss_response)));
    router.register_backend(std::make_unique<MockBackend>(
        "duckduckgo", std::move(ddg_response)));
    auto bing = std::make_unique<MockBackend>("bing_cn", std::move(bing_response));
    auto* bing_raw = bing.get();
    router.register_backend(std::move(bing));
    router.resolve_active(Region::Global);

    auto tool = create_web_search_tool(router, cfg);
    ToolContext ctx;
    auto result = tool.execute(R"({"query": "current news", "limit": 3})", ctx);
    ASSERT_TRUE(result.success);
    EXPECT_NE(result.output.find("Backend: rss"), std::string::npos);
    EXPECT_NE(result.output.find("Backend: duckduckgo"), std::string::npos);
    EXPECT_EQ(result.output.find("bing_cn"), std::string::npos);
    EXPECT_EQ(result.output.find("bing.example"), std::string::npos);
    EXPECT_EQ(bing_raw->last_limit, -1);
}

TEST_F(WebSearchToolTest, DefaultDomesticSearchKeepsProvenanceAndPartialWarnings) {
    for (const auto region : {Region::Unknown, Region::Cn}) {
        WebSearchConfig cfg;
        BackendRouter router(cfg);
        auto domestic = make_resp("domestic", 2);
        domestic.hits[0].backend_name = "anysearch";
        domestic.hits[1].backend_name = "so360";
        domestic.warnings.push_back("fixture warning");
        auto rss = make_resp("rss", 1);
        rss.hits[0].url = "https://feed.example/item";
        router.register_backend(std::make_unique<MockBackend>("domestic", std::move(domestic)));
        router.register_backend(std::make_unique<MockBackend>("rss", std::move(rss)));
        router.resolve_active(region);

        ToolContext ctx;
        auto tool = create_web_search_tool(router, cfg);
        const auto result = tool.execute(R"({"query":"新闻","limit":3})", ctx);
        ASSERT_TRUE(result.success);
        const auto primary = result.output.find("Backend: anysearch");
        const auto feed = result.output.find("Backend: rss");
        const auto secondary = result.output.find("Backend: so360");
        EXPECT_LT(primary, feed);
        EXPECT_LT(feed, secondary);
        EXPECT_NE(secondary, std::string::npos);
        EXPECT_NE(result.output.find("fixture warning"), std::string::npos);
        EXPECT_EQ(result.output.find("duckduckgo"), std::string::npos);
    }
}

// 场景:query 缺失 / 空串 → Disabled 错误,router 不被调用
TEST_F(WebSearchToolTest, EmptyQueryRejectedBeforeRouter) {
    WebSearchConfig cfg;
    cfg.backend = "duckduckgo";
    BackendRouter router(cfg);
    auto mock = std::make_unique<MockBackend>("duckduckgo", make_resp("duckduckgo", 1));
    auto* mock_raw = mock.get();
    router.register_backend(std::move(mock));
    router.register_backend(std::make_unique<MockBackend>(
        "bing_cn", make_resp("bing_cn", 1)));
    router.resolve_active(Region::Global);

    auto tool = create_web_search_tool(router, cfg);
    ToolContext ctx;
    auto r = tool.execute(R"({"query": ""})", ctx);
    EXPECT_FALSE(r.success);
    EXPECT_NE(r.output.find("query is required"), std::string::npos);
    EXPECT_EQ(mock_raw->last_limit, -1); // 未调
}

TEST_F(WebSearchToolTest, QueryOver200UnicodeCharactersRejectedBeforeRouter) {
    WebSearchConfig cfg;
    cfg.backend = "duckduckgo";
    BackendRouter router(cfg);
    auto mock = std::make_unique<MockBackend>("duckduckgo", make_resp("duckduckgo", 1));
    auto* mock_raw = mock.get();
    router.register_backend(std::move(mock));
    router.resolve_active(Region::Global);

    std::string query;
    for (int i = 0; i < 201; ++i) query += u8"搜";
    auto tool = create_web_search_tool(router, cfg);
    EXPECT_EQ(tool.definition.parameters["properties"]["query"]["maxLength"], 200);
    ToolContext ctx;
    auto r = tool.execute(nlohmann::json{{"query", query}}.dump(), ctx);
    EXPECT_FALSE(r.success);
    EXPECT_NE(r.output.find("200 characters"), std::string::npos);
    EXPECT_EQ(mock_raw->last_limit, -1);
}

// 场景:limit 超过配置 max_results → clamp 到 cfg.max_results
TEST_F(WebSearchToolTest, LimitClampedToConfigMaxResults) {
    WebSearchConfig cfg;
    cfg.backend = "duckduckgo";
    cfg.max_results = 3;
    BackendRouter router(cfg);
    auto mock = std::make_unique<MockBackend>("duckduckgo", make_resp("duckduckgo", 3));
    auto* mock_raw = mock.get();
    router.register_backend(std::move(mock));
    router.register_backend(std::make_unique<MockBackend>(
        "bing_cn", make_resp("bing_cn", 1)));
    router.resolve_active(Region::Global);

    auto tool = create_web_search_tool(router, cfg);
    ToolContext ctx;
    auto r = tool.execute(R"({"query": "x", "limit": 50})", ctx);
    EXPECT_TRUE(r.success);
    EXPECT_EQ(mock_raw->last_limit, 3); // clamp 到 cfg.max_results
}

// 场景:limit 超过 hard cap 10 也被 clamp(即使 cfg.max_results 允许更大)
TEST_F(WebSearchToolTest, LimitHardCappedAt10) {
    WebSearchConfig cfg;
    cfg.backend = "duckduckgo";
    cfg.max_results = 10; // 上限 10(load_config 已校验)
    BackendRouter router(cfg);
    auto mock = std::make_unique<MockBackend>("duckduckgo", make_resp("duckduckgo", 5));
    auto* mock_raw = mock.get();
    router.register_backend(std::move(mock));
    router.register_backend(std::make_unique<MockBackend>(
        "bing_cn", make_resp("bing_cn", 1)));
    router.resolve_active(Region::Global);

    auto tool = create_web_search_tool(router, cfg);
    ToolContext ctx;
    auto r = tool.execute(R"({"query": "x", "limit": 100})", ctx);
    EXPECT_TRUE(r.success);
    EXPECT_EQ(mock_raw->last_limit, 10);
}

// 场景:失败文本格式包含 kind / backend / message
TEST_F(WebSearchToolTest, ErrorTextFormat) {
    WebSearchConfig cfg;
    cfg.backend = "duckduckgo";
    BackendRouter router(cfg);
    router.register_backend(std::make_unique<MockBackend>(
        "duckduckgo",
        SearchError{SearchError::Kind::Network, "ddg unreachable", "duckduckgo"}));
    auto bing = std::make_unique<MockBackend>(
        "bing_cn",
        SearchError{SearchError::Kind::Network, "bing unreachable", "bing_cn"});
    auto* bing_raw = bing.get();
    router.register_backend(std::move(bing));
    router.resolve_active(Region::Global);

    auto tool = create_web_search_tool(router, cfg);
    ToolContext ctx;
    auto r = tool.execute(R"({"query": "x"})", ctx);
    EXPECT_FALSE(r.success);
    EXPECT_NE(r.output.find("Web search failed"), std::string::npos);
    EXPECT_NE(r.output.find("Network"), std::string::npos);
    EXPECT_NE(r.output.find("duckduckgo"), std::string::npos);
    EXPECT_EQ(r.output.find("bing_cn"), std::string::npos);
    EXPECT_EQ(bing_raw->last_limit, -1);
    ASSERT_TRUE(r.summary.has_value());
    EXPECT_EQ(r.summary->verb, "web_search");
}

// 场景:format_results_markdown 中 snippet 含 newline 被折叠成空格
TEST(WebSearchFormat, SnippetNewlineCollapsed) {
    SearchResponse resp;
    resp.backend_name = "duckduckgo";
    resp.hits.push_back({"T", "https://x", "Line one.\nLine two."});
    auto out = format_results_markdown("q", resp);
    EXPECT_NE(out.find("Line one. Line two."), std::string::npos);
    EXPECT_EQ(out.find("Line one.\nLine two."), std::string::npos);
}

TEST(WebSearchFormat, RssMetadataRenderedWhenPresent) {
    SearchResponse resp;
    resp.backend_name = "rss";
    SearchHit hit{"T", "https://x", "Summary"};
    hit.source = "Kubernetes Blog";
    hit.published_at = "2026-07-31T16:00:00Z";
    resp.hits.push_back(std::move(hit));
    auto out = format_results_markdown("q", resp);
    EXPECT_NE(out.find("Kubernetes Blog"), std::string::npos);
    EXPECT_NE(out.find("2026-07-31T16:00:00Z"), std::string::npos);
}

TEST(WebSearchFormat, ParallelResultRendersBackendProvenanceAndWarnings) {
    SearchResponse resp;
    resp.backend_name = "parallel";
    SearchHit hit{"T", "https://x", "Summary"};
    hit.backend_name = "rss";
    hit.source = "Kubernetes Blog";
    resp.hits.push_back(std::move(hit));
    resp.warnings.push_back("duckduckgo: HTTP 429");

    auto out = format_results_markdown("q", resp);
    EXPECT_NE(out.find("Backend: rss"), std::string::npos);
    EXPECT_NE(out.find("Source: Kubernetes Blog"), std::string::npos);
    EXPECT_NE(out.find("Warnings:"), std::string::npos);
    EXPECT_NE(out.find("duckduckgo: HTTP 429"), std::string::npos);
}

// 场景:format_error_text 在有 fallback_err 时输出两行
TEST(WebSearchFormat, ErrorTextWithFallback) {
    SearchError primary{SearchError::Kind::Network, "rss-fail", "rss"};
    SearchError fb{SearchError::Kind::Network, "ddg-fail", "duckduckgo"};
    auto out = format_error_text(primary, &fb);
    EXPECT_NE(out.find("Web search failed: Network error from rss: rss-fail"),
              std::string::npos);
    EXPECT_NE(out.find("Tried fallback duckduckgo: ddg-fail"), std::string::npos);
}

// 场景:中文 query 进入 ToolSummary 时按 UTF-8 codepoint 截断,不能截断到半个字节序列。
TEST_F(WebSearchToolTest, SummaryTruncationKeepsUtf8ValidityForChineseQuery) {
    WebSearchConfig cfg;
    cfg.backend = "duckduckgo";
    BackendRouter router(cfg);
    auto mock = std::make_unique<MockBackend>(
        "duckduckgo", make_resp("duckduckgo", 1));
    router.register_backend(std::move(mock));
    router.resolve_active(Region::Cn);

    auto tool = create_web_search_tool(router, cfg);
    ToolContext ctx;
    const std::string query =
        u8"今天天气热点评新闻头条中国经济科技体育娱乐社会国际"
        u8"今天天气热点评新闻头条中国经济科技体育娱乐社会国际";
    nlohmann::json args = {
        {"query", query},
        {"limit", 1},
    };

    auto r = tool.execute(args.dump(), ctx);
    ASSERT_TRUE(r.success);
    ASSERT_TRUE(r.summary.has_value());

    nlohmann::json encoded = {
        {"object", r.summary->object},
        {"output", r.output},
    };
    EXPECT_NO_THROW({
        std::string dumped = encoded.dump();
        EXPECT_FALSE(dumped.empty());
    });
    EXPECT_NE(r.summary->object.find("…"), std::string::npos);
}

// 场景:错误摘要里的中文错误文本同样按 UTF-8 安全截断,不能在 JSON dump 时炸掉。
TEST_F(WebSearchToolTest, ErrorSummaryTruncationKeepsUtf8Validity) {
    WebSearchConfig cfg;
    cfg.backend = "duckduckgo";
    BackendRouter router(cfg);
    const std::string long_error =
        u8"搜索服务返回了很长的中文错误消息用于验证截断不会破坏UTF8编码并且仍然可以安全序列化到JSON中";
    router.register_backend(std::make_unique<MockBackend>(
        "duckduckgo",
        SearchError{SearchError::Kind::Network, long_error, "duckduckgo"}));
    router.resolve_active(Region::Cn);

    auto tool = create_web_search_tool(router, cfg);
    ToolContext ctx;
    auto r = tool.execute(nlohmann::json{{"query", u8"中文查询测试"}}.dump(), ctx);
    ASSERT_FALSE(r.success);
    ASSERT_TRUE(r.summary.has_value());

    nlohmann::json encoded = {
        {"object", r.summary->object},
        {"metrics", nlohmann::json::array()},
    };
    for (const auto& [k, v] : r.summary->metrics) {
        encoded["metrics"].push_back(nlohmann::json::array({k, v}));
    }
    EXPECT_NO_THROW({
        std::string dumped = encoded.dump();
        EXPECT_FALSE(dumped.empty());
    });
}

namespace {

// 第一次搜索时代理回 407(登记等待登录并返回网络错误),之后正常返回结果。
class ProxyGatedBackend : public WebSearchBackend {
public:
    std::string name() const override { return "duckduckgo"; }
    bool requires_api_key() const override { return false; }
    std::variant<SearchResponse, SearchError>
    search(std::string_view, int, const std::atomic<bool>*) override {
        if (calls.fetch_add(1) == 0) {
            acecode::network::report_proxy_auth_required(
                "http://proxy.corp:8080", "https://html.duckduckgo.com/html/?q=x", false);
            return SearchError{SearchError::Kind::Network,
                               "CONNECT tunnel failed, response 407", "duckduckgo"};
        }
        return make_resp("duckduckgo", 2);
    }
    std::atomic<int> calls{0};
};

// 内存凭据存储 + 「页面在线」的通知桩,避免碰本机 Windows 凭据管理器。
struct ProxySignInScope {
    explicit ProxySignInScope(int delivered) {
        acecode::network::reset_proxy_auth_state_for_testing();
        acecode::network::ProxyCredentialStore store;
        store.load = [](const std::string&) { return std::optional<acecode::network::ProxyCredential>{}; };
        store.save = [](const std::string&, const acecode::network::ProxyCredential&, std::string*) { return true; };
        store.erase = [](const std::string&) { return true; };
        acecode::network::set_proxy_credential_store_for_testing(store);
        acecode::network::set_proxy_auth_listener(
            [delivered](const acecode::network::ProxyAuthPending&) { return delivered; });
    }
    ~ProxySignInScope() {
        acecode::network::set_proxy_auth_listener(nullptr);
        acecode::network::set_proxy_credential_store_for_testing(std::nullopt);
        acecode::network::reset_proxy_auth_state_for_testing();
    }
};

} // namespace

// 场景:内网代理要求登录(实测报错 "CONNECT tunnel failed, response 407"),页面弹出登录框,
// 用户填写后保存。
// 期望:工具等用户登录,然后自动重搜一次并返回结果,不需要用户再问一遍。
TEST_F(WebSearchToolTest, ProxySignInRetriesSearchOnceAfterUserSignsIn) {
    ProxySignInScope scope(/*delivered=*/1);
    WebSearchConfig cfg;
    cfg.backend = "duckduckgo";
    BackendRouter router(cfg);
    auto backend = std::make_unique<ProxyGatedBackend>();
    auto* gated = backend.get();
    router.register_backend(std::move(backend));
    router.resolve_active(Region::Global);
    auto tool = create_web_search_tool(router, cfg);

    std::thread user([] {
        for (int i = 0; i < 50 && !acecode::network::pending_proxy_auth(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        acecode::network::resolve_proxy_auth("proxy.corp:8080");
    });
    ToolContext ctx;
    auto r = tool.execute(R"({"query": "x"})", ctx);
    user.join();

    EXPECT_TRUE(r.success) << r.output;
    EXPECT_EQ(gated->calls.load(), 2);
}

// 场景:同样撞到 407,但没有页面能弹窗(TUI / headless / 消息通道)。
// 期望:不等待、不重试,错误里告诉模型「代理要求登录」,让它如实转告用户。
TEST_F(WebSearchToolTest, ProxySignInWithoutUiReportsReasonImmediately) {
    ProxySignInScope scope(/*delivered=*/0);
    WebSearchConfig cfg;
    cfg.backend = "duckduckgo";
    BackendRouter router(cfg);
    auto backend = std::make_unique<ProxyGatedBackend>();
    auto* gated = backend.get();
    router.register_backend(std::move(backend));
    router.resolve_active(Region::Global);
    auto tool = create_web_search_tool(router, cfg);

    const auto started = std::chrono::steady_clock::now();
    ToolContext ctx;
    auto r = tool.execute(R"({"query": "x"})", ctx);
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(5));
    EXPECT_FALSE(r.success);
    EXPECT_NE(r.output.find("requires sign-in (HTTP 407)"), std::string::npos) << r.output;
    EXPECT_EQ(gated->calls.load(), 1);
}
