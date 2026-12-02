#include "tool/web_search/bing_cn_backend.hpp"
#include "tool/web_search/engine_parsers.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

using namespace acecode;
using namespace acecode::web_search;

namespace {

// 真实结果页裁剪出来的夹具(tests/fixtures/web_search/):结果块原样保留,只删了 script /
// style 的内容和百度的 s-data 注释。
std::string fixture(const char* name) {
    const auto path = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
                      "fixtures" / "web_search" / name;
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    EXPECT_FALSE(text.str().empty()) << path;
    return text.str();
}

template <typename Visitor>
std::vector<SearchHit> collect(const std::string& html, Visitor visitor) {
    std::vector<SearchHit> hits;
    visitor(html, [&hits](SearchHit hit) {
        hits.push_back(std::move(hit));
        return true;
    });
    return hits;
}

} // namespace

// 场景:百度结果页里有百科卡片、「大家还在搜」(都是 result-op,mu 是假地址)和三条普通结果。
// 期望:只出三条普通结果;地址取 mu 里的真实地址(不是 baidu.com/link 跳转链);
// 摘要按 summary-text_ 前缀认出来(后缀是构建哈希,每次发版会变)。
TEST(EngineParsers, BaiduTakesOrganicResultsWithRealAddresses) {
    const auto hits = collect(fixture("baidu_results.html"), visit_baidu_results);
    ASSERT_EQ(hits.size(), 3u);
    EXPECT_EQ(hits[0].url, "https://docs.python.org/zh-cn/3/library/asyncio.html");
    EXPECT_NE(hits[0].title.find("asyncio"), std::string::npos) << hits[0].title;
    EXPECT_NE(hits[0].snippet.find("asyncio"), std::string::npos) << hits[0].snippet;
    EXPECT_EQ(hits[1].url, "https://developer.aliyun.com/article/1709841");
    EXPECT_EQ(hits[2].url, "https://www.runoob.com/python3/python-asyncio.html");
    for (const auto& hit : hits) {
        EXPECT_EQ(hit.backend_name, "baidu");
        EXPECT_FALSE(hit.title.empty());
        EXPECT_FALSE(hit.snippet.empty()) << hit.url;
        EXPECT_EQ(hit.url.find("baidu.com"), std::string::npos) << hit.url;
    }
}

// 场景:百度连续请求几次后回「百度安全验证」页(本机实测第二次请求起就是这个页面)。
// 期望:解析不出任何结果(由调用方按验证页报出,不当成「没有结果」)。
TEST(EngineParsers, BaiduVerificationPageHasNoResults) {
    EXPECT_TRUE(collect(fixture("baidu_verification.html"), visit_baidu_results).empty());
}

// 场景:搜狗结果页里有提示块(没有 <h3>)、两条 React 模板结果(标题链接就是真实地址)、
// 一条 struct 模板结果(标题链接是 /link?url= 跳转链,真实地址在 data-url)。
// 期望:三条结果,地址都是真实地址,两种模板的摘要都取得到。
TEST(EngineParsers, SogouCoversBothResultTemplates) {
    const auto hits = collect(fixture("sogou_results.html"), visit_sogou_results);
    ASSERT_EQ(hits.size(), 3u);
    EXPECT_EQ(hits[0].url, "https://blog.csdn.net/huozhe01/article/details/161623078");
    EXPECT_EQ(hits[1].url, "https://developer.aliyun.com/article/1704951");
    EXPECT_EQ(hits[2].url, "https://m.zpedu.com/it/ityw/38680.html");
    for (const auto& hit : hits) {
        EXPECT_EQ(hit.backend_name, "sogou");
        EXPECT_FALSE(hit.title.empty());
        EXPECT_FALSE(hit.snippet.empty()) << hit.url;
        EXPECT_EQ(hit.url.find("sogou.com"), std::string::npos) << hit.url;
    }
}

// 场景:必应国际版(ensearch=1)结果页,标题链接是 bing.com/ck/a 跳转链。
// 期望:沿用必应解析,解出真实地址。
TEST(EngineParsers, BingInternationalPageDecodesRedirects) {
    auto parsed = parse_bing_cn_html(fixture("bing_international_results.html"), 10);
    ASSERT_TRUE(std::holds_alternative<std::vector<SearchHit>>(parsed));
    const auto& hits = std::get<std::vector<SearchHit>>(parsed);
    ASSERT_EQ(hits.size(), 2u);
    for (const auto& hit : hits) {
        EXPECT_EQ(hit.url.rfind("http", 0), 0u) << hit.url;
        EXPECT_EQ(hit.url.find("bing.com/ck/"), std::string::npos) << hit.url;
        EXPECT_FALSE(hit.title.empty());
    }
}
