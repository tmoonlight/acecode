#pragma once

// 联网搜索 backend 抽象。RSS、DuckDuckGo、必应中国以及后续 API 搜索源
// 都实现这个接口,让 BackendRouter 可统一驱动。
//
// 设计:
//   - search() 返回 std::variant<SearchResponse, SearchError>,与既有工具
//     ToolResult 风格(success bool + 可选错误)保持兼容,且强制调用方两路都处理
//   - abort 是非拥有指针,实现要 ≤100ms 内观察并返回(参考 bash_tool ctx.abort)
//   - SearchError::Kind 区分 Network / Parse / RateLimited / Disabled,让上层
//     的 BackendRouter 可以决定 fallback 或并行部分成功策略

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace acecode {

struct SearchHit {
    std::string title;
    std::string url;
    std::string snippet;
    std::string source;        // Optional publisher/feed name.
    std::string published_at;  // Optional ISO-8601 publication time.
    std::string backend_name;  // Backend that produced this hit.
};

struct SearchResponse {
    std::vector<SearchHit> hits;
    std::string backend_name;   // "parallel" / "rss" / "duckduckgo" / ...
    int duration_ms = 0;        // 单次 search() 实际耗时
    std::vector<std::string> warnings; // Non-fatal per-backend failures.
};

struct SearchError {
    // Network    — DNS/超时/连接拒绝/HTTP 5xx,会触发 BackendRouter 自动 fallback
    // Parse      — HTML 结构变化导致解析不出结果,fallback 也救不了,直接报告
    // RateLimited— HTTP 429 / 平台显式限流,告诉 LLM 别再重试
    // Disabled   — 输入非法(如 query 为空)/工具未启用,不发请求
    enum class Kind { Network, Parse, RateLimited, Disabled, Verification, ProxyAuth };
    Kind kind = Kind::Network;
    std::string message;
    std::string backend_name;   // 出错的 backend(便于 router 决策)
    int retry_after_seconds = 0;
    bool so360_challenge = false; // Only for this request, never inherited from cooldown.
};

namespace web_search {

// Process-local diagnostic metadata. Never store queries, URLs or upstream messages.
struct SourceStatus {
    std::string name;
    std::string status;
    int elapsed_ms = 0;
    int cooldown_seconds = 0;
};

class SourceHealth {
public:
    using Clock = std::chrono::steady_clock;
    std::optional<SearchError> paused(const std::string& source, Clock::time_point now = Clock::now()) const;
    void record(const std::string& source, const SearchError* error, int elapsed_ms,
                Clock::time_point now = Clock::now());
    std::vector<SourceStatus> snapshot(Clock::time_point now = Clock::now()) const;

private:
    struct Entry {
        SourceStatus status;
        Clock::time_point until{};
        int failures = 0;
        SearchError::Kind kind = SearchError::Kind::Network;
    };
    mutable std::mutex mu_;
    std::map<std::string, Entry> entries_;
};

int retry_after_seconds(const std::string& header);

} // namespace web_search

class WebSearchBackend {
public:
    virtual ~WebSearchBackend() = default;

    web_search::SourceHealth health;

    // backend 短名,与配置 / state.json / 命令使用的 token 保持一致。
    virtual std::string name() const = 0;

    // 是否需要 API key(用于启动期校验和 /websearch use 提示)。
    virtual bool requires_api_key() const = 0;

    // 同步执行一次搜索。
    //   query: 已 trim 过的非空查询串
    //   limit: 已 clamp 到 [1, 10] 的结果数量上限
    //   abort: 非拥有指针。非空时,实现需在不超过 100ms 内观察其变化并返回
    //          SearchError{Network, "aborted"};为空时不需要轮询。
    virtual std::variant<SearchResponse, SearchError> search(
        std::string_view query,
        int limit,
        const std::atomic<bool>* abort) = 0;
};

} // namespace acecode
