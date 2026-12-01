#pragma once

#include "duckduckgo_backend.hpp"

#include <cstdint>
#include <string_view>
#include <vector>

namespace acecode::web_search {

// 360 返回的不是结果页(访问异常 / 人机验证 / 网关提示页)的累计次数。工具在一次搜索
// 前后比较,变了且没拿到结果时,在内置浏览器里打开同一个 360 搜索页让用户验证。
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

class DomesticBackend final : public WebSearchBackend {
public:
    explicit DomesticBackend(int timeout_ms, DomesticFetchFn fetch = {});
    std::string name() const override { return "domestic"; }
    bool requires_api_key() const override { return false; }
    std::variant<SearchResponse, SearchError> search(
        std::string_view query, int limit, const std::atomic<bool>* abort) override;

private:
    int timeout_ms_;
    DomesticFetchFn fetch_;
};

} // namespace acecode::web_search
