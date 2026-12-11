#pragma once

// 后台任务通知在「送到模型」那一刻才知道的信息:晚了多久送到、会话在任务运行期间
// 有没有被停止过、这条通知有没有为它开回合。登记表生成通知时不知道这些,由 AgentLoop
// 在写进历史之前补上;补完就定死,之后的请求不再改动(提示词缓存前缀不变)。

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>

namespace acecode {

struct BackgroundDelivery {
    std::int64_t delivered_at_ms = 0;
    // 会话最近一次被停止的时刻;0 = 没停过。
    std::int64_t stopped_at_ms = 0;
    // false = 这个会话是被一起停掉的子代理,停它的不一定是用户。
    bool stopped_by_user = true;
    // 只写进记录,没有为它开回合。
    bool recorded = false;
};

// 本地时间,带时区:「2026-12-10 21:05:17 +0800」。模型没有时钟,通知里给绝对时刻。
std::string background_local_time_text(std::int64_t unix_ms);

// text 是 <background-task> 通知正文,task 是它的 metadata.background_task。
// 补充说明插在结束标签之前;recorded 时同时在 task 里记 recorded = true。
void complete_background_notice(std::string& text, nlohmann::json& task,
                                const BackgroundDelivery& delivery);

} // namespace acecode
