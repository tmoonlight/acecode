#pragma once
#include "peers/peer_store.hpp"
#include "config/config.hpp"
#include "provider/session_model_binding.hpp"
#include <memory>
#include <optional>
#include <string>
namespace acecode {
struct InteractiveCliOptions;
class HookManager; class ToolExecutor; class SkillRegistry; class MemoryRuntime;
class McpManager; class DesktopAccount; class SkillUsageStore; struct WorkspaceToolDeps;
class AgentBrowserStoreLifecycle; class TrajectoryMaintenance;
namespace desktop { class WorkspaceRegistry; }
}
namespace acecode::tui {
class TuiServices {
public:
    TuiServices();
    ~TuiServices();
    TuiServices(const TuiServices&) = delete;
    TuiServices& operator=(const TuiServices&) = delete;
    bool initialize(const InteractiveCliOptions& cli, const std::string& cwd, const std::string& argv0_dir);
    // Declaration order preserves lifetime of dependencies retained by tools.
    std::unique_ptr<HookManager> hooks;
    // Shared with requests that outlive the window; the catalog in config holds it weakly.
    std::shared_ptr<DesktopAccount> account;
    AppConfig config;
    SessionModelBinding model_binding;
    std::unique_ptr<ToolExecutor> tools;
    // Shared with in-flight peer tool invocations; tools retain weak references.
    std::shared_ptr<peers::PeerStore> peer_store;
    std::unique_ptr<SkillRegistry> skills;
    std::shared_ptr<MemoryRuntime> memory;
    std::unique_ptr<McpManager> mcp;
    std::unique_ptr<desktop::WorkspaceRegistry> workspaces;
    // Shared by workspace tool closures and this service owner.
    std::shared_ptr<WorkspaceToolDeps> workspace_tool_deps;
    // Shared with UI state and session skill callbacks, persisted at one store.
    std::shared_ptr<SkillUsageStore> skill_usage;
    // TUI 删除 / 分叉会话时给 Desktop 记 Agent Browser cookie 存储待办。
    std::unique_ptr<AgentBrowserStoreLifecycle> agent_browser_stores;
    // 后台压缩旧版本留下的超大轨迹文件(与 daemon 同一份实现,跨进程互斥)。
    std::unique_ptr<TrajectoryMaintenance> trajectory_maintenance;
    std::optional<std::string> cwd_model_override;
    ModelProfile initial_model;
};
}
