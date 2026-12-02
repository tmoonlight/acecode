#pragma once

// 国内线路的混合搜索:同时向 AnySearch、百度、搜狗、360 和必应(国际版)发请求,各家
// 分别解析,再按 AnySearch → 百度 → 搜狗 → 360 轮流取、按地址去重;必应只在这四家凑不够
// 条数时补位(匿名请求下必应常常只按第一个词匹配,结果跑题)。一家被拦、超时或改版,
// 其它几家照常出结果。神马搜索对普通请求直接给验证码,不在其中。
//
// 前四家凑够条数后最多再等 1 秒(只有必应凑够时等 3 秒),剩下没回来的不再等。代理带着
// 保存的登录账号时,先单独发一个请求(最多用一半时间),过了代理再并发:错误密码同时发出
// 多次会锁住域账号。

#include "duckduckgo_backend.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace acecode::web_search {

// 360 返回的不是结果页(访问异常 / 人机验证 / 网关提示页)的累计次数。工具在一次搜索
// 前后比较,变了且没拿到结果时,在内置浏览器里打开同一个 360 搜索页让用户验证。
// 只有 360 计数:浏览器那一步只会打开 360。
std::uint64_t so360_challenge_count();

// 页面标题像 360 的访问异常 / 人机验证页(浏览器路径与 HTTP 路径共用这组字样)。
bool so360_title_looks_like_challenge(std::string_view title);

// 我们自己拼的 360 搜索地址。给用户打开的只能是它,不用响应正文里解析出的地址。
std::string so360_search_url(std::string_view query);

// 360 结果页 HTML → 搜索结果,与 HTTP 路径同一套过滤、去重与截断(浏览器读回的页面用)。
std::vector<SearchHit> so360_hits_from_html(std::string_view html, int limit);

// Empty JSON body selects GET. The transport borrows the cancellation flag
// only for the synchronous request.
using DomesticFetchFn = std::function<HttpProbeResult(
    const std::string& url, const std::string& json_body, int timeout_ms,
    const std::atomic<bool>* abort)>;

// 这个地址的请求会不会带上保存的代理登录账号(测试注入)。
using SavedSignInFn = std::function<bool(const std::string& url)>;

class DomesticBackend final : public WebSearchBackend {
public:
    // fetch 为空用真实 HTTP;注入了 fetch 而没给 saved_sign_in 时按「没有保存的账号」处理。
    explicit DomesticBackend(int timeout_ms, DomesticFetchFn fetch = {},
                             SavedSignInFn saved_sign_in = {});
    std::string name() const override { return "domestic"; }
    bool requires_api_key() const override { return false; }
    std::variant<SearchResponse, SearchError> search(
        std::string_view query, int limit, const std::atomic<bool>* abort) override;

private:
    int timeout_ms_;
    DomesticFetchFn fetch_;
    SavedSignInFn saved_sign_in_;
};

} // namespace acecode::web_search
