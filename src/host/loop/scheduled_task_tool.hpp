#pragma once

#include "loop_store.hpp"
#include "tool/tool_executor.hpp"

#include <memory>
#include <shared_mutex>

namespace acecode {
struct AppConfig;
namespace desktop { class WorkspaceRegistry; }
}

namespace acecode::loop {

class LoopScheduler;

// 把补丁合并到现有任务后的结果。
struct ScheduledTaskUpdate {
    LoopDefinition current;
    LoopDefinition merged;
    // 变了的项,用户可见的名字(“执行时间”“提示词”…)。
    std::vector<std::string> changed;
    // 提示词 / 工作区 / 工作树变了:到点执行的内容或位置不一样,保存前要用户确认。
    bool changes_execution = false;
};

// Owned by the daemon; borrowed dependencies outlive registry shutdown. Tool
// closures only hold a weak_ptr, and lock it for each synchronous operation.
class ScheduledTaskService {
public:
    using Clock = std::function<std::int64_t()>;
    ScheduledTaskService(LoopStore& store, const AppConfig& config,
                         std::shared_mutex& config_mutex,
                         desktop::WorkspaceRegistry& workspaces,
                         std::string projects_dir,
                         LoopScheduler* scheduler = nullptr, // nullable, borrowed
                         Clock clock = {});

    std::optional<LoopDefinition> prepare(nlohmann::json body, ValidationError& error) const;
    ToolResult create(const LoopDefinition& definition);

    std::optional<LoopDefinition> find(const std::string& id, ValidationError& error) const;
    // id 为空列出全部(长提示词截短);给 id 时返回这一个任务的完整内容和最近几次运行。
    ToolResult list(const std::string& id) const;
    // patch 只含要改的字段,没给的沿用现值;执行权限永远沿用现值,模型参数改不了。
    std::optional<ScheduledTaskUpdate> plan_update(const std::string& id,
                                                   const nlohmann::json& patch,
                                                   ValidationError& error) const;
    // 保存前按最新状态重新合并校验。permission_mode 非空 = 用户刚选的执行权限;
    // execution_change_confirmed = 用户已确认这次会改执行内容。
    ToolResult update(const std::string& id, const nlohmann::json& patch,
                      const std::string& permission_mode = {},
                      bool execution_change_confirmed = false);
    // 与页面上的启用开关同一条路,不重新校验任务的其它内容。
    ToolResult set_enabled(const std::string& id, bool enabled);
    ToolResult remove(const std::string& id);

private:
    std::vector<std::string> model_names() const;
    std::function<std::optional<std::string>(const std::string&)> workspace_resolver() const;

    LoopStore& store_;
    const AppConfig& config_;
    std::shared_mutex& config_mutex_;
    desktop::WorkspaceRegistry& workspaces_;
    std::string projects_dir_;
    LoopScheduler* scheduler_; // nullable, borrowed
    Clock clock_;
};

// True when a task prompt still carries the request to create a scheduled task
// ("建立定时任务，每天…", "/scheduled-task", "create a scheduled task"). Such a prompt
// would ask every run to schedule again, so AI creation rejects it.
bool prompt_requests_scheduled_task_creation(const std::string& prompt);

ToolImpl create_scheduled_task_tool(std::weak_ptr<ScheduledTaskService> service);
ToolImpl list_scheduled_tasks_tool(std::weak_ptr<ScheduledTaskService> service);
ToolImpl update_scheduled_task_tool(std::weak_ptr<ScheduledTaskService> service);
ToolImpl delete_scheduled_task_tool(std::weak_ptr<ScheduledTaskService> service);

// 四个工具一起注册:都按 scheduled-task 技能延迟开放。
void register_scheduled_task_tools(ToolExecutor& tools,
                                   const std::shared_ptr<ScheduledTaskService>& service);

} // namespace acecode::loop
