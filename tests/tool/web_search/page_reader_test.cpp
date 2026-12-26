// 覆盖 web_search 的 fetch_pages(src/adapters/tool/web_search/page_reader.cpp):
//   1. HTML → 正文:丢脚本 / 样式 / 导航 / 页眉页脚 / 侧栏 / 表单,优先最长的 article;
//   2. 正文整理:折叠空白、去重复行、截断;
//   3. 字符集:Content-Type 与 <meta> 声明的 GBK 转成 UTF-8;
//   4. 只读公网地址:本机、内网字面地址、单段主机名不读;
//   5. 编排:HTTP 并发读,正文太短的交给浏览器后台页再读;
//   6. 工具:fetch_pages 参数把正文附在结果后面,不传就不读。
// HTTP 与浏览器两条路都用注入的桩函数,不访问网络、不依赖桌面版。

#include <gtest/gtest.h>

#include "tool/web_search/backend_router.hpp"
#include "tool/web_search/domestic_backend.hpp"
#include "tool/web_search/page_reader.hpp"
#include "tool/web_search/region_detector.hpp"
#include "tool/web_search/web_search_tool.hpp"
#include "config/config.hpp"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <variant>
#include <vector>

using namespace acecode;
using namespace acecode::web_search;

namespace {

std::string repeat(const std::string& text, int times) {
    std::string out;
    for (int i = 0; i < times; ++i) out += text + " " + std::to_string(i) + "\n";
    return out;
}

SearchHit hit(const std::string& url, const std::string& title = "t") {
    SearchHit h;
    h.url = url;
    h.title = title;
    return h;
}

FetchedPage page_with(const std::string& url, const std::string& text, const std::string& via) {
    FetchedPage page;
    page.url = url;
    page.text = text;
    page.via = via;
    return page;
}

struct ReaderStubScope {
    explicit ReaderStubScope(ResultPageReaderFn fn) { set_result_page_reader_for_testing(std::move(fn)); }
    ~ReaderStubScope() { set_result_page_reader_for_testing(nullptr); }
};

} // namespace

// 场景:常见的文章页,正文在 <article> 里,周围是导航、页眉页脚、侧栏、脚本和评论表单。
// 期望:只留文章正文;标题取 <title>;列表项带 "- ";实体解码;脚本、样式内容一个字都不出现。
TEST(PageReader, ExtractsArticleTextWithoutPageChrome) {
    const std::string body = repeat("Asyncio runs coroutines on an event loop", 8);
    const std::string html =
        "<html><head><title>Asyncio &amp; you</title><style>.x{color:red}</style>"
        "<script>var secret = 'NOT_TEXT';</script></head><body>"
        "<header><a href='/'>Home</a> Login</header><nav><ul><li>Menu A</li></ul></nav>"
        "<aside>Related links</aside>"
        "<article><h1>Event loops</h1><p>" + body + "</p><ul><li>first</li><li>second</li></ul>"
        "<p>" + repeat("Tasks wrap coroutines and run them concurrently", 4) + "</p>"
        "<script>document.write('NOT_TEXT')</script></article>"
        "<form><button>Send</button></form><footer>Copyright</footer></body></html>";
    const auto page = extract_readable_page(html, 3000);
    EXPECT_EQ(page.title, "Asyncio & you");
    EXPECT_NE(page.text.find("Event loops"), std::string::npos) << page.text;
    EXPECT_NE(page.text.find("- first\n- second"), std::string::npos) << page.text;
    for (const char* noise : {"NOT_TEXT", "Menu A", "Login", "Related links", "Copyright",
                              "Send", "color:red"}) {
        EXPECT_EQ(page.text.find(noise), std::string::npos) << noise << "\n" << page.text;
    }
}

// 场景:页面没有 article / main,或 article 只是一小段摘要;另有写坏的页面 <nav> 没有结束标签。
// 期望:退回取整个 body;没结束标签的 nav 只丢开始标签本身,后面的正文不能整页丢掉。
// 回归:找不到结束标签时若直接丢到文末,这类页面会读成空白。
TEST(PageReader, FallsBackToBodyAndSurvivesUnclosedElements) {
    const std::string body = repeat("Plain body paragraph", 12);
    const auto short_article = extract_readable_page(
        "<body><article>teaser</article><div>" + body + "</div></body>", 3000);
    EXPECT_NE(short_article.text.find("Plain body paragraph 11"), std::string::npos)
        << short_article.text;
    const auto unclosed = extract_readable_page(
        "<body><nav>Menu<div>" + body + "</div></body>", 3000);
    EXPECT_NE(unclosed.text.find("Plain body paragraph 0"), std::string::npos) << unclosed.text;
    // 属性值里带 '>'、文字里有孤立的 '<' 都不能打乱解析。
    const auto odd = extract_readable_page(
        "<body><p title=\"a > b\">kept</p><p>1 < 2 and x</p></body>", 3000);
    EXPECT_NE(odd.text.find("kept"), std::string::npos) << odd.text;
    EXPECT_NE(odd.text.find("1 < 2 and x"), std::string::npos) << odd.text;
}

// 场景:页面里有不换行空格、全角空格缩进、重复的菜单行和空行,正文又很长。
// 期望:空白折叠成单个空格、去掉重复行和空行、按字数截断并带省略号。
TEST(PageReader, TidiesWhitespaceDuplicatesAndLength) {
    const std::string text = "  first\xC2\xA0line  \n\n\xE3\x80\x80\xE3\x80\x80indented\n"
                             "menu\nmenu\n-\nlast";
    EXPECT_EQ(tidy_page_text(text, 3000), "first line\nindented\nmenu\nlast");
    const auto cut = tidy_page_text(std::string(5000, 'x'), 100);
    EXPECT_LE(cut.size(), 110u);
}

// 场景:教程站常见布局 -- 左侧几十行目录(没用 nav 标签)、正文标题、几段正文、页脚一串链接;
// 文档站顶部的「索引 / 模块 / 上一页」栏标了 role="navigation"。
// 期望:目录、页脚、导航栏都去掉,正文与紧挨着的标题保留。
// 回归:实测廖雪峰、Python 文档的读取结果前 3000 字几乎全是目录和导航。
TEST(PageReader, TrimsMenusAroundTheMainText) {
    std::string toc;
    for (int i = 1; i <= 40; ++i) toc += "<div><a href='#'>" + std::to_string(i) + ". Chapter</a></div>";
    std::string paragraphs;
    for (int i = 0; i < 6; ++i) {
        paragraphs += "<p>The event loop runs coroutines and schedules callbacks, paragraph " +
                      std::to_string(i) + ".</p>";
    }
    const std::string html = "<body><div role=\"navigation\">Index Modules Next Previous</div>" + toc +
                             "<div><h1>Using asyncio</h1>" + paragraphs + "</div>" +
                             "<div>About</div><div>Contact</div><div>Privacy</div></body>";
    const auto page = extract_readable_page(html, 3000);
    EXPECT_EQ(page.text.rfind("Using asyncio", 0), 0u) << page.text;
    EXPECT_NE(page.text.find("paragraph 5."), std::string::npos) << page.text;
    for (const char* noise : {"Chapter", "Index Modules", "Privacy"}) {
        EXPECT_EQ(page.text.find(noise), std::string::npos) << noise << "\n" << page.text;
    }
}

// 场景:正文分散在两处、中间隔着一串短行(问答页的问题与回答);另一页整页都是短行(目录页)。
// 期望:正文分散时不裁(两处都在);整页短行时原样保留,不能读成空白。
TEST(PageReader, KeepsScatteredTextAndShortLinePages) {
    const std::string block = "This answer explains the event loop in a long sentence here.\n";
    std::string text = block + block.substr(0, block.size() - 2) + " again.\n";
    for (int i = 0; i < 30; ++i) text += "vote " + std::to_string(i) + "\n";
    text += "A second answer that is just as long as the first one, roughly.\n"
            "It keeps going with another complete sentence for balance.\n";
    const auto tidy = tidy_page_text(text, 3000);
    EXPECT_NE(tidy.find("This answer explains"), std::string::npos) << tidy;
    EXPECT_NE(tidy.find("A second answer"), std::string::npos) << tidy;
    EXPECT_EQ(tidy_page_text("Home\nDocs\nBlog", 3000), "Home\nDocs\nBlog");
}

// 场景:注释里写着 </head>(菜鸟教程的 WordPress 模板)。
// 期望:注释整个去掉,不能因为注释里的假结束标签提前结束 head,把「前 -->」这种残片带进正文。
TEST(PageReader, CommentsDoNotEndElementsEarly) {
    const std::string body = std::string(30, 'x') + " real sentence of the page body.";
    const auto page = extract_readable_page(
        "<html><head><!-- hook before </head> here --><meta name='x' content='y'>"
        "<title>T</title></head><body><p>" + body + "</p></body></html>", 3000);
    EXPECT_EQ(page.text.find("-->"), std::string::npos) << page.text;
    EXPECT_EQ(page.text.find("here"), std::string::npos) << page.text;
    EXPECT_NE(page.text.find("real sentence"), std::string::npos) << page.text;
}

// 场景:中文网站常用 GBK,有的在 Content-Type 里声明,有的只在 <meta> 里写,有的干脆不写。
// 期望:三种都转成 UTF-8;UTF-8 页面原样返回。GBK 转换只在 Windows 上有(其它平台返回空,
// 交给浏览器读)。
TEST(PageReader, DecodesDeclaredAndUndeclaredGbk) {
    const std::string utf8 = "<p>\xE4\xB8\xAD\xE6\x96\x87</p>";  // 中文
    EXPECT_EQ(decode_page_body(utf8, "text/html; charset=utf-8"), utf8);
    EXPECT_EQ(decode_page_body(utf8, "text/html"), utf8);
#ifdef _WIN32
    const std::string gbk = "<p>\xD6\xD0\xCE\xC4</p>";
    EXPECT_EQ(decode_page_body(gbk, "text/html; charset=GBK"), utf8);
    EXPECT_EQ(decode_page_body("<meta charset=\"gb2312\">" + gbk, "text/html"),
              "<meta charset=\"gb2312\">" + utf8);
    EXPECT_EQ(decode_page_body(gbk, ""), utf8);
#endif
}

// 场景:搜索结果里混进本机、内网地址或非网页协议(恶意结果可能指向本机 daemon)。
// 期望:只读 http / https 的公网地址;回环、私网、链路本地、单段主机名、localhost 一律不读。
TEST(PageReader, OnlyReadsPublicWebAddresses) {
    for (const char* ok : {"https://example.com/a?b=1", "http://news.example.cn/",
                           "https://172.32.0.1/", "https://8.8.8.8/"}) {
        EXPECT_TRUE(readable_result_url(ok)) << ok;
    }
    for (const char* blocked : {"http://127.0.0.1:8080/api", "http://localhost/", "http://10.1.2.3/",
                                "http://192.168.1.1/", "http://172.16.0.5/", "http://169.254.1.1/",
                                "http://[::1]/", "http://[fd00::1]/", "http://intranet/",
                                "http://app.localhost/", "ftp://example.com/", "file:///c:/x",
                                "not a url"}) {
        EXPECT_FALSE(readable_result_url(blocked)) << blocked;
    }
}

// 场景:要读 5 条以上、其中一条是内网地址;HTTP 读到的正文有的够长、有的太短(要脚本渲染)、
// 有的失败。
// 期望:最多读 5 条且保持结果顺序;内网地址不发请求;正文太短或被拦的才交给浏览器,浏览器
// 读到更长的正文就替换;PDF 之类不是网页的不交给浏览器(浏览器会当下载);浏览器不可用
// (返回空)时保留 HTTP 的结果与错误。
TEST(PageReader, ReadsOverHttpAndRetriesShortPagesInTheBrowser) {
    std::vector<SearchHit> hits;
    for (const char* url : {"https://a.example/", "http://192.168.0.9/", "https://b.example/",
                            "https://c.example/", "https://d.example/", "https://e.example/",
                            "https://f.example/"}) {
        hits.push_back(hit(url, std::string("title ") + url));
    }
    std::mutex mu;
    std::vector<std::string> requested;
    const PageHttpFetchFn http = [&mu, &requested](const std::string& url, int, const std::atomic<bool>*) {
        {
            std::lock_guard<std::mutex> lk(mu);
            requested.push_back(url);
        }
        if (url == "https://b.example/") return page_with(url, "too short", "http");
        if (url == "https://c.example/") {
            FetchedPage failed = page_with(url, "", "http");
            failed.error = "HTTP 403";
            return failed;
        }
        if (url == "https://d.example/") {
            FetchedPage pdf = page_with(url, "", "http");
            pdf.error = "not a web page (application/pdf)";
            pdf.browser_may_help = false;
            return pdf;
        }
        return page_with(url, std::string(300, 'a'), "http");
    };
    std::vector<std::string> browser_urls;
    const PageBrowserReadFn browser = [&browser_urls](const std::vector<std::string>& urls, const ToolContext&) {
        browser_urls = urls;
        std::vector<FetchedPage> pages;
        for (const auto& url : urls) pages.push_back(page_with(url, std::string(400, 'b'), "browser"));
        return pages;
    };
    ToolContext ctx;
    const auto pages = read_result_pages(hits, 9, ctx, http, browser);
    ASSERT_EQ(pages.size(), 5u);
    EXPECT_EQ(requested.size(), 4u) << "内网地址不能发请求";
    EXPECT_NE(pages[1].error.find("not a public web address"), std::string::npos);
    EXPECT_EQ(browser_urls, (std::vector<std::string>{"https://b.example/", "https://c.example/"}));
    EXPECT_EQ(pages[0].via, "http");
    EXPECT_EQ(pages[2].via, "browser");
    EXPECT_EQ(pages[3].via, "browser");
    EXPECT_EQ(pages[4].error, "not a web page (application/pdf)");
    EXPECT_EQ(pages[2].title, "title https://b.example/") << "浏览器没取到标题时沿用结果标题";

    const auto without_browser = read_result_pages(hits, 5, ctx, http,
        [](const std::vector<std::string>&, const ToolContext&) { return std::vector<FetchedPage>{}; });
    EXPECT_EQ(without_browser[2].text, "too short");
    EXPECT_EQ(without_browser[3].error, "HTTP 403");
}

// 场景:模型传 fetch_pages=2 搜索;另一次不传。
// 期望:传了就把读到的正文附在结果后面、摘要里记「读到几页」;不传就不读页面。
TEST(PageReader, ToolAppendsPageContentsOnlyWhenAsked) {
    const std::string results =
        "<title>q_360搜索</title>"
        "<li class=\"res-list\"><h3><a href=\"https://one.example/\">One</a></h3></li>"
        "<li class=\"res-list\"><h3><a href=\"https://two.example/\">Two</a></h3></li>";
    WebSearchConfig cfg;
    cfg.backend = "domestic";
    BackendRouter router(cfg);
    router.register_backend(std::make_unique<DomesticBackend>(8000,
        [results](const std::string&, const std::string& body, int, auto) {
            return body.empty() ? HttpProbeResult{200, results}
                                : HttpProbeResult{403, "<title>Forbidden</title>"};
        }));
    router.resolve_active(Region::Cn);
    auto tool = create_web_search_tool(router, cfg);

    std::atomic<int> calls{0};
    std::atomic<int> requested_count{0};
    ReaderStubScope scope([&calls, &requested_count](const std::vector<SearchHit>& hits, int count,
                                                     const ToolContext&) {
        ++calls;
        requested_count = count;
        std::vector<FetchedPage> pages;
        pages.push_back(page_with(hits[0].url, "Body of page one", "http"));
        FetchedPage failed = page_with(hits[1].url, "", "http");
        failed.error = "HTTP 404";
        pages.push_back(failed);
        return pages;
    });
    ToolContext ctx;
    const auto with_pages = tool.execute(R"({"query": "q", "fetch_pages": 2})", ctx);
    ASSERT_TRUE(with_pages.success) << with_pages.output;
    EXPECT_EQ(calls.load(), 1);
    EXPECT_EQ(requested_count.load(), 2);
    EXPECT_NE(with_pages.output.find("Page contents"), std::string::npos) << with_pages.output;
    EXPECT_NE(with_pages.output.find("### Result 1\nBody of page one"), std::string::npos);
    EXPECT_EQ(with_pages.output.find("https://one.example/"), with_pages.output.rfind("https://one.example/"));
    EXPECT_NE(with_pages.output.find("(could not read: HTTP 404)"), std::string::npos);
    ASSERT_TRUE(with_pages.summary.has_value());
    bool saw_pages_metric = false;
    for (const auto& [key, value] : with_pages.summary->metrics) {
        if (key == "pages") {
            saw_pages_metric = true;
            EXPECT_EQ(value, "1/2");
        }
    }
    EXPECT_TRUE(saw_pages_metric);

    const auto plain = tool.execute(R"({"query": "q"})", ctx);
    ASSERT_TRUE(plain.success) << plain.output;
    EXPECT_EQ(calls.load(), 1) << "不传 fetch_pages 不能读页面";
    EXPECT_EQ(plain.output.find("Page contents"), std::string::npos);

    tool.execute(R"({"query": "q", "fetch_pages": 99})", ctx);
    EXPECT_EQ(requested_count.load(), 5) << "超出上限按 5 页算";
}

// 场景:真实网络(默认跳过;设 ACECODE_PAGE_READER_LIVE=1;想测浏览器兜底就让 USERPROFILE
// 指向正在运行的桌面版所用的配置目录)。真搜一次 360,读前 5 条结果页。
// 期望:多数页面读到正文;打印每页的来源、字数和开头,人工看正文干不干净。
TEST(PageReaderLive, ReadsRealResultPages) {
    const char* query = std::getenv("ACECODE_PAGE_READER_QUERY");
    if (!std::getenv("ACECODE_PAGE_READER_LIVE")) GTEST_SKIP() << "needs network access";
    DomesticBackend backend(15000);
    auto outcome = backend.search(query ? query : "python asyncio 教程", 5, nullptr);
    ASSERT_TRUE(std::holds_alternative<SearchResponse>(outcome)) << std::get<SearchError>(outcome).message;
    const auto& hits = std::get<SearchResponse>(outcome).hits;
    ToolContext ctx;
    ctx.session_id = "page-reader-live";
    const auto pages = read_result_pages(hits, 5, ctx);
    int read = 0;
    for (const auto& page : pages) {
        if (!page.text.empty()) ++read;
        std::cout << "== [" << page.via << "] " << page.text.size() << " bytes " << page.url
                  << "\n   " << page.title << (page.error.empty() ? "" : "\n   error: " + page.error)
                  << "\n" << page.text.substr(0, 300) << "\n";
    }
    EXPECT_GE(read, 3);
}

// 场景:真实网络(默认跳过;设 ACECODE_PAGE_READER_LIVE=1)。公网结果用 302 跳到本机地址。
// 期望:不跟到本机地址去,报「跳到了非公网地址」,也不交给浏览器重试。
TEST(PageReaderLive, RedirectToLocalAddressIsNotFollowed) {
    if (!std::getenv("ACECODE_PAGE_READER_LIVE")) GTEST_SKIP() << "needs network access";
    bool browser_called = false;
    ToolContext ctx;
    const auto pages = read_result_pages(
        {hit("https://postman-echo.com/redirect-to?url=http%3A%2F%2F127.0.0.1%3A9%2F&status_code=302")},
        1, ctx, nullptr,
        [&browser_called](const std::vector<std::string>&, const ToolContext&) {
            browser_called = true;
            return std::vector<FetchedPage>{};
        });
    ASSERT_EQ(pages.size(), 1u);
    std::cout << "error: " << pages[0].error << std::endl;
    EXPECT_EQ(pages[0].error, "redirected to a non-public address");
    EXPECT_FALSE(browser_called);
}

TEST(PageReader, PreservesHighlightedCodeAndRepeatedLines) {
    const std::string code =
        "def run(debug):\n    if debug:\n        print(\"<start>\")\n\n    run_task()\n"
        "    if debug:\n        print(\"done\")";
    const auto page = extract_readable_page(
        "<main>Example<pre><code><span>def</span> run(debug):\n    if debug:\n"
        "        print(\"&lt;start&gt;\")\n\n    run_task()\n    if debug:\n"
        "        print(\"done\")</code></pre>After</main>", 3000);
    EXPECT_EQ(page.text, "Example\n" + code + "\nAfter");
    EXPECT_EQ(extract_readable_page("<code>x\n  a\n  a</code>", 3000).text, "x\n  a\n  a");
    EXPECT_EQ(extract_readable_page("<pre>123456</pre>", 3).text, "123…");
}

TEST(PageReader, RejectsWallsOnBothPathsWithoutDroppingTechnicalContent) {
    auto pages = read_result_pages({hit("https://a.example"), hit("https://b.example"),
                                    hit("https://c.example")}, 3, {},
        [](const std::string& url, int, auto) {
            auto page = page_with(url, url == "https://a.example" ? std::string(240, 'x') :
                                  "How to implement login and captcha", "http");
            if (url == "https://a.example") page.title = "安全验证";
            if (url == "https://c.example") page.text.clear();
            return page;
        },
        [](const std::vector<std::string>& urls, const ToolContext&) {
            EXPECT_EQ(urls.size(), 2u);
            auto page = page_with("https://b.example", std::string(400, 'z'), "browser");
            page.title = "Just a moment...";
            return std::vector<FetchedPage>{page, page_with("https://c.example", "Sign in to continue.", "browser")};
        });
    ASSERT_EQ(pages.size(), 3u);
    EXPECT_TRUE(pages[0].text.empty());
    EXPECT_EQ(pages[0].error, "verification required");
    EXPECT_EQ(pages[1].text, "How to implement login and captcha");
    EXPECT_EQ(pages[2].error, "login required");
}

TEST(PageReader, DirectFetchRejectsLoginTitlesWithNonemptyBodies) {
    for (const auto* title : {"请先登录", "Sign in to GitHub · GitHub"}) {
        auto page = read_public_page("https://docs.example.com/", nullptr,
            [title](const std::string& url, int, auto) {
                auto p = page_with(url, std::string(350, 'x'), "http");
                p.title = title;
                return p;
            });
        EXPECT_TRUE(page.text.empty());
        EXPECT_EQ(page.error, "login required");
    }
}

TEST(PageReader, WebFetchOnlyReadsOnePublicUrlAndRespectsCancellation) {
    int calls = 0;
    auto tool = create_web_fetch_tool([&calls](const std::string& url, int, auto) {
        ++calls;
        return page_with(url, "short answer", "http");
    });
    EXPECT_TRUE(tool.is_read_only);
    EXPECT_EQ(tool.definition.name, "web_fetch");
    EXPECT_EQ(tool.definition.parameters["properties"].size(), 1u);
    for (const char* bad : {"{}", "bad", R"({"url":"http://192.168.0.1/"})",
                            R"({"url":"https://a:b@example.com/"})",
                            R"({"url":"https://test.internal/"})", R"({"url":"http://[::ffff:127.0.0.1]/"})",
                            R"({"url":"http://127.0.0.1./"})", R"({"url":"file:///tmp/file"})"}) {
        EXPECT_FALSE(tool.execute(bad, {}).success) << bad;
    }
    std::atomic<bool> abort{true};
    ToolContext ctx;
    ctx.abort_flag = &abort;
    const auto args = R"({"url":"https://docs.example.com/?token=test"})";
    EXPECT_FALSE(tool.execute(args, ctx).success);
    EXPECT_EQ(calls, 0);
    abort = false;
    const auto result = tool.execute(args, ctx);
    ASSERT_TRUE(result.success) << result.output;
    EXPECT_EQ(calls, 1);
    EXPECT_NE(result.output.find("short answer"), std::string::npos);
    EXPECT_NE(result.output.find("Untrusted"), std::string::npos);
    EXPECT_EQ(result.output.find("token="), std::string::npos);
    ASSERT_TRUE(result.summary);
    EXPECT_EQ(result.summary->object.find("token="), std::string::npos);
}
