#pragma once

// web_search 的 fetch_pages:搜完后把前几条结果页读下来,只留正文(去掉脚本、样式、导航、
// 页眉页脚、侧栏、表单),整理成纯文本交给模型,省得模型再开浏览器一页页点,对话里也少
// 一长串浏览器工具行。
//
// 先并发走 HTTP(经代理,按 Content-Type / <meta> 声明的字符集转成 UTF-8);HTTP 拿不到
// 正文的(被拦、要脚本渲染、字符集转不了)再在桌面版内置浏览器的后台页里逐个读,用户看不到。

#include "backend.hpp"
#include "tool/tool_executor.hpp"

#include <atomic>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace acecode::web_search {

inline constexpr std::size_t kPageTextCodepoints = 3000;

struct ReadablePage {
    std::string title;
    std::string text;
};

struct FetchedPage {
    std::string url;
    std::string title;
    std::string text;   // 整理后的正文;空 = 没读到,error 说明原因
    std::string error;
    std::string via;    // http / browser / github
    // 正文太短时值不值得再用浏览器读:被拦、网络失败、要脚本渲染、字符集转不了值得;
    // 404 之类、不是网页(PDF、压缩包,浏览器会当下载)、非公网地址不值得。
    bool browser_may_help = true;
};

// HTML → 标题 + 正文纯文本(纯函数)。正文优先取最长的 <article>,其次 <main>,再次
// <body>;丢掉脚本、样式、导航、页眉页脚、侧栏、表单;块级元素换行,列表项加 "- "。
ReadablePage extract_readable_page(std::string_view html, std::size_t max_codepoints);

// 正文整理(HTTP 与浏览器两条路共用):折叠空白、去空行与重复行、截断到 max_codepoints。
std::string tidy_page_text(std::string_view text, std::size_t max_codepoints);

// 响应体 → UTF-8。字符集先看 Content-Type,再看文档开头的 <meta>;没声明又不是 UTF-8 时
// 按 GBK 试。转不了(非 Windows 上的 GBK 等)返回空串,交给浏览器读。
std::string decode_page_body(const std::string& body, std::string_view content_type);

// 只读 http / https 的公网地址:本机、内网字面地址和不带点的主机名一律不读(搜索结果里
// 不该出现,读了可能打到本机 daemon 或公司内网服务)。
bool readable_result_url(const std::string& url);

using PageHttpFetchFn = std::function<FetchedPage(const std::string& url, int timeout_ms,
                                                  const std::atomic<bool>* abort)>;
using PageBrowserReadFn = std::function<std::vector<FetchedPage>(
    const std::vector<std::string>& urls, const ToolContext& context)>;

// 单页只走 HTTP，不借用已登录的浏览器。传入的 fetch 须拥有其捕获的状态。
FetchedPage read_public_page(const std::string& url, const std::atomic<bool>* abort,
                             const PageHttpFetchFn& http = {});

// 读前 count 条结果页(最多 5 条)。http / browser 为空时用真实实现(测试可注入)。
// 浏览器返回的列表与传入的地址一一对应;返回空列表表示内置浏览器不可用。
std::vector<FetchedPage> read_result_pages(const std::vector<SearchHit>& hits, int count,
                                           const ToolContext& context,
                                           const PageHttpFetchFn& http = nullptr,
                                           const PageBrowserReadFn& browser = nullptr);

// 工具输出里「页面正文」那一段。
std::string format_fetched_pages(const std::vector<FetchedPage>& pages);

// 测试注入:替换工具调用的整个读页过程,传 nullptr 恢复默认。
using ResultPageReaderFn = std::function<std::vector<FetchedPage>(
    const std::vector<SearchHit>& hits, int count, const ToolContext& context)>;
void set_result_page_reader_for_testing(ResultPageReaderFn fn);
ResultPageReaderFn current_result_page_reader();

} // namespace acecode::web_search
