#pragma once

// 360 人机验证交给用户:HTTP 路径拿到访问异常 / 验证页后,在 ACECode 桌面版的内置浏览器
// 里打开同一个 360 搜索页(按会话身份建页,前端会自动切到它),用户在页面里完成验证,
// 工具读回结果页。验证结果留在浏览器里,之后同一会话的 360 搜索都从这个页面读,不用再验。
//
// 没有桌面版(网页远程、TUI、headless)时 attempted=false,工具只把原因告诉模型。

#include "backend.hpp"
#include "tool/tool_executor.hpp"

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <vector>

namespace acecode::web_search {

struct So360BrowserOutcome {
    bool attempted = false;       // 内置浏览器可用且已打开页面
    std::vector<SearchHit> hits;  // 读回的结果(backend_name = so360)
    std::string error;            // attempted 但没拿到结果的原因(给模型看)
};

using So360BrowserProgressFn = std::function<void(const std::string&)>;
using So360BrowserSearchFn = std::function<So360BrowserOutcome(
    const std::string& query, int limit, const ToolContext& context,
    const So360BrowserProgressFn& progress)>;

// 同一进程里串行执行(并发的两次搜索共用一个页面,用户只验证一次)。最多等 3 分钟;
// 用户关掉页面或中止回合时立即返回。
So360BrowserOutcome so360_search_in_browser(const std::string& query, int limit,
                                            const ToolContext& context,
                                            const So360BrowserProgressFn& progress);

// 测试注入:替换浏览器路径,传 nullptr 恢复默认。
void set_so360_browser_search_for_testing(So360BrowserSearchFn fn);
So360BrowserSearchFn current_so360_browser_search();

// 页面状态 → 下一步(纯函数,便于单测)。page 是页面里求值得到的
// {ready, title, results, match}:match = 地址里的 q 参数等于这次的搜索词。
enum class So360PageStep { Read, NoResults, Wait };
So360PageStep so360_page_step(const nlohmann::json& page);

} // namespace acecode::web_search
