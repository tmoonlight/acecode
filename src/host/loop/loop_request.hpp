#pragma once

#include "loop_types.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace acecode {
struct AppConfig;
}

namespace acecode::loop {

// 定时任务可选的模型:本地保存的模型,加上桌面版登录账号带来的模型(随页面第一次
// 同步才发布进 desktop_catalog)。与新建会话解析模型用的是同一份合并表。调用方持配置读锁。
std::vector<std::string> loop_model_names(const AppConfig& config);

// 账号模型的名字形如「(acecode:<账号 id>) <模型 id>」。
bool is_account_model_name(const std::string& name);

// The resolver is borrowed synchronously; this function never retains it.
bool parse_loop_request(const nlohmann::json& body,
                        std::int64_t now_ms,
                        const std::vector<std::string>& model_names,
                        const std::function<std::optional<std::string>(const std::string&)>& workspace_cwd,
                        LoopDefinition& out,
                        ValidationError& error);

} // namespace acecode::loop
