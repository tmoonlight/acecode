#include "mcp_scope.hpp"
#include "config/mcp_config.hpp"
#include "plugins/plugin_catalog.hpp"
#include "utils/logger.hpp"

namespace acecode {
ToolCapabilityPolicy mcp_scope_policy(
    const AppConfig* config,
    const std::string& cwd,
    const std::optional<std::vector<std::string>>& selected_servers,
    McpManager* manager,
    ToolExecutor* tools) {
    ToolCapabilityPolicy policy;
    if (!config && !selected_servers) return policy;
    auto project = cwd.empty() ? McpServerMap{} : load_project_mcp_config(cwd);
    // 插件的工作区级启用:只在这个工作区启用的插件服务器按项目级服务器接入;
    // 全局启用、这个工作区停用的从会话白名单里去掉。
    const auto plugin_delta = plugins::workspace_plugin_mcp_delta(cwd);
    for (auto it = plugin_delta.added.begin(); it != plugin_delta.added.end(); ++it) {
        if (project.count(it.key())) continue;
        try {
            for (auto& [name, server] : parse_mcp_config(nlohmann::json{{it.key(), it.value()}}))
                project.emplace(name, std::move(server));
        } catch (const std::exception& e) {
            LOG_WARN("[plugins] skipped workspace MCP server " + it.key() + ": " + e.what());
        }
    }
    if (manager && tools && !cwd.empty()) manager->reconcile_scope(cwd, project, *tools);
    const auto effective = effective_mcp_config(config ? config->mcp_servers : McpServerMap{}, project);
    std::unordered_set<std::string> allowed;
    const auto owner = [&](const std::string& name) {
        return project.count(name) ? mcp_project_server_id(cwd, name) : name;
    };
    if (selected_servers) {
        for (const auto& name : *selected_servers) {
            // Unknown public names may be provided by registered tool owners;
            // keep expert selections compatible, but never accept an internal
            // project owner as a user-facing server name.
            if (name.empty() || name.find('/') != std::string::npos) continue;
            const auto id = owner(name);
            allowed.insert(id);
            if (manager && tools) (void)manager->enable(id, *tools);
        }
    } else {
        for (const auto& [name, server] : effective) {
            if (server.disabled || plugin_delta.removed.count(name)) continue;
            allowed.insert(owner(name));
        }
    }
    policy.mcp_servers = std::move(allowed);
    return policy;
}
} // namespace acecode
