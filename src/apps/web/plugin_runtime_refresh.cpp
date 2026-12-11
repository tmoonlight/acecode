#include "web/plugin_runtime_refresh.hpp"

#include "config/config.hpp"
#include "hooks/hook_manager.hpp"
#include "hooks/hook_registry.hpp"
#include "plugins/plugin_catalog.hpp"
#include "session_host/session_registry.hpp"
#include "tool/mcp_manager.hpp"
#include "tool/tool_executor.hpp"
#include "utils/logger.hpp"

#include <mutex>

namespace acecode::web {

void refresh_plugin_runtime(const PluginRuntimeTargets& targets) {
    plugins::invalidate_process_plugin_catalog();
    if (targets.hook_manager) {
        std::string trust_error;
        const auto store = load_hook_trust_store_from_path(default_hook_trust_state_path(), &trust_error);
        if (!trust_error.empty()) LOG_WARN("[plugins] " + trust_error);
        HookLoadOptions options;
        options.feature_enabled = targets.app_config ? targets.app_config->features.hooks : true;
        options.cwd = targets.cwd;
        options.project_trusted = true;
        targets.hook_manager->refresh_registry(load_hook_registry(options, &store));
    }
    if (targets.mcp_manager && targets.tools && targets.app_config) {
        AppConfig snapshot;
        if (targets.app_config_mutex) {
            std::shared_lock<std::shared_mutex> lock(*targets.app_config_mutex);
            snapshot = *targets.app_config;
        } else {
            snapshot = *targets.app_config;
        }
        targets.mcp_manager->reconcile_scope("", snapshot.mcp_servers, *targets.tools);
        if (targets.session_registry) targets.session_registry->refresh_mcp_policy(snapshot);
    }
    if (targets.sync_channels) targets.sync_channels();
}

} // namespace acecode::web
