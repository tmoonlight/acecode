#pragma once

// 360 被拦时改用 ACECode 桌面版的内置浏览器:HTTP 路径拿到访问异常 / 验证 / 其它非结果页后,
// 先在后台页(用户看不到)打开同一个 360 搜索页,浏览器带着 Cookie,360 常常直接给结果,
// 读到就静默返回;后台页也被拦时才另开一页显示给用户(前端自动切到它),用户完成验证后
// 读回结果。验证结果留在浏览器的 Cookie 里,之后的后台页就能直接读到。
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
    bool shown = false;           // 后台页被拦,另开了一页让用户验证
    std::vector<SearchHit> hits;  // 读回的结果(backend_name = so360)
    std::string error;            // attempted 但没拿到结果的原因(给模型看)
};

using So360BrowserProgressFn = std::function<void(const std::string&)>;
using So360BrowserSearchFn = std::function<So360BrowserOutcome(
    const std::string& query, int limit, const ToolContext& context,
    const So360BrowserProgressFn& progress)>;

// 同一进程里串行执行(并发的搜索排队,用户只验证一次)。后台页最多等 25 秒,显示给用户的
// 页面最多等 3 分钟;用户关掉页面或中止回合时立即返回。
So360BrowserOutcome so360_search_in_browser(const std::string& query, int limit,
                                            const ToolContext& context,
                                            const So360BrowserProgressFn& progress);

// 测试注入:替换浏览器路径,传 nullptr 恢复默认。
void set_so360_browser_search_for_testing(So360BrowserSearchFn fn);
// 测试注入:替换打开的地址(在线测试用 360 首页模拟「被拦」),传 nullptr 恢复默认。
void set_so360_page_url_for_testing(std::function<std::string(const std::string&)> fn);
So360BrowserSearchFn current_so360_browser_search();

// 页面状态 → 下一步(纯函数,便于单测)。page 是页面里求值得到的
// {ready, title, results, blank, ...}。页面每次都是新建的,不会读到上一次的结果页。
// Read = 有结果条目;NoResults = 360 结果页但没有条目;Challenge = 加载完了却是验证页或
// 认不出的页面;Wait = 还在加载(或还是空白页)。
enum class So360PageStep { Read, NoResults, Challenge, Wait };
So360PageStep so360_page_step(const nlohmann::json& page);

} // namespace acecode::web_search
