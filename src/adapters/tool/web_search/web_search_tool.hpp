#pragma once

// web_search 与 web_fetch 共用 web_search.enabled 开关。前者调用搜索后端，
// 后者只读一个公网地址，不打开浏览器。

#include "backend.hpp"
#include "page_reader.hpp"
#include "tool/tool_executor.hpp"
#include "config/config.hpp"

namespace acecode::web_search {

class BackendRouter;

ToolImpl create_web_fetch_tool(PageHttpFetchFn fetch = {});

// 创建工具实现。router 引用要在工具调用期间保持有效(进程生命周期)。
ToolImpl create_web_search_tool(BackendRouter& router, const WebSearchConfig& cfg);

// 暴露给单测的内部辅助:把 SearchResponse 渲染成给 LLM 的 markdown 文本。
std::string format_results_markdown(const std::string& query,
                                    const SearchResponse& resp);

// 渲染失败信息。primary_err 是直接错误;fallback_err 可选,描述对侧也失败。
std::string format_error_text(const SearchError& primary_err,
                              const SearchError* fallback_err);

} // namespace acecode::web_search
