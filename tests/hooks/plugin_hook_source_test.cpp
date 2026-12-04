// 插件钩子作为「插件」来源加载、照常走审核、执行时注入插件变量的测试。

#include "hooks/hook_manager.hpp"
#include "hooks/hook_registry.hpp"
#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_store.hpp"
#include "test_support/plugins/plugin_fixture.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

using namespace acecode;
using acecode_test::PluginTempDir;

namespace {

void install_hook_plugin(const PluginTempDir& dir, const std::string& folder, const std::string& command) {
    dir.write(folder + "/.claude-plugin/plugin.json", R"({"name":"hooky"})");
    dir.write(folder + "/hooks/hooks.json",
              std::string(R"({"hooks":{"Stop":[{"hooks":[{"type":"command","command":)") +
                  nlohmann::json(command).dump() + "}]}]}}");
    plugins::InstalledPlugin record;
    record.name = "hooky";
    record.install_path = path_to_utf8(dir.root() / folder);
    ASSERT_TRUE(plugins::put_installed_plugin(dir.data_dir(), record));
}

HookLoadOptions isolated_options(const PluginTempDir& dir) {
    HookLoadOptions options;
    options.acecode_home = path_to_utf8(dir.root() / "home");
    options.codex_home = path_to_utf8(dir.root() / "codex");
    options.include_project_sources = false;
    return options;
}

const NormalizedHook* plugin_hook(const HookRegistrySnapshot& snapshot) {
    for (const auto& hook : snapshot.hooks) {
        if (hook.plugin_name == "hooky") return &hook;
    }
    return nullptr;
}

} // namespace

// 场景:启用的插件带一个 Stop 钩子;用户还没审核过。
// 期望:钩子以 plugin 来源出现、待审核;来源 id 用插件名而不是带版本号的安装路径;
// 审核(信任)后状态变为已信任。快照关闭时插件钩子不出现。
TEST(PluginHooks, LoadedAsPendingPluginSourceWithStableId) {
    PluginTempDir dir("hooks");
    install_hook_plugin(dir, "v1", "echo ${CLAUDE_PLUGIN_ROOT}");
    EXPECT_EQ(plugin_hook(load_hook_registry(isolated_options(dir))), nullptr);

    plugins::ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::nullopt});
    HookTrustStore store;
    auto snapshot = load_hook_registry(isolated_options(dir), &store);
    const auto* hook = plugin_hook(snapshot);
    ASSERT_NE(hook, nullptr);
    EXPECT_EQ(hook->source_scope, HookSourceScope::Plugin);
    EXPECT_EQ(hook->trust_status, HookTrustStatus::PendingReview);
    EXPECT_EQ(hook->source_id, "plugin:codex_json:plugin:hooky");
    trust_hook_definition(store, *hook);
    snapshot = load_hook_registry(isolated_options(dir), &store);
    EXPECT_EQ(plugin_hook(snapshot)->trust_status, HookTrustStatus::Trusted);
}

// 场景:插件升级到新版本目录,钩子定义原文没变;之后又出了一个改了命令的版本。
// 期望:没变时沿用原来的信任(不用重新审核);命令变了回到待审核。
TEST(PluginHooks, TrustSurvivesUpgradeUntilDefinitionChanges) {
    PluginTempDir dir("hooks-upgrade");
    install_hook_plugin(dir, "v1", "echo one");
    plugins::ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::nullopt});
    HookTrustStore store;
    trust_hook_definition(store, *plugin_hook(load_hook_registry(isolated_options(dir), &store)));

    install_hook_plugin(dir, "v2", "echo one");
    plugins::invalidate_process_plugin_catalog();
    EXPECT_EQ(plugin_hook(load_hook_registry(isolated_options(dir), &store))->trust_status,
              HookTrustStatus::Trusted);

    install_hook_plugin(dir, "v3", "echo two");
    plugins::invalidate_process_plugin_catalog();
    EXPECT_EQ(plugin_hook(load_hook_registry(isolated_options(dir), &store))->trust_status,
              HookTrustStatus::PendingReview);
}

// 场景:已信任的插件钩子在 Stop 事件上执行。
// 期望:命令里的 ${CLAUDE_PLUGIN_ROOT} 被替换成插件目录;环境里有 ACECODE_PLUGIN_ROOT、
// CLAUDE_PLUGIN_ROOT 与 CLAUDE_PROJECT_DIR;插件被停用后同一个钩子不再执行。
TEST(PluginHooks, ExecutionSubstitutesVariablesAndInjectsEnvironment) {
    PluginTempDir dir("hooks-exec");
    install_hook_plugin(dir, "v1", "run ${CLAUDE_PLUGIN_ROOT}/h.py");
    plugins::ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::nullopt});
    HookTrustStore store;
    auto snapshot = load_hook_registry(isolated_options(dir), &store);
    trust_hook_definition(store, *plugin_hook(snapshot));
    snapshot = load_hook_registry(isolated_options(dir), &store);

    std::vector<std::string> commands;
    HookEnvironment seen;
    HookManager manager(snapshot, HookProcessRunner{},
        [&commands, &seen](const std::string& command, const std::string&, int, const std::string&,
                           const HookEnvironment& environment) {
            commands.push_back(command);
            seen = environment;
            HookProcessResult result;
            result.started = true;
            result.exit_code = 0;
            return result;
        });
    HookDispatchRequest request;
    request.event_name = "Stop";
    request.cwd = path_to_utf8(dir.root());
    manager.dispatch_codex(request);
    const std::string root = path_to_utf8_generic(dir.root() / "v1");
    ASSERT_EQ(commands.size(), 1u);
    EXPECT_EQ(commands[0], "run " + root + "/h.py");
    EXPECT_EQ(seen.at("ACECODE_PLUGIN_ROOT"), root);
    EXPECT_EQ(seen.at("CLAUDE_PLUGIN_ROOT"), root);
    EXPECT_EQ(seen.at("CLAUDE_PROJECT_DIR"), request.cwd);

    ASSERT_TRUE(plugins::set_plugin_enabled(dir.data_dir(), "hooky", false));
    plugins::invalidate_process_plugin_catalog();
    manager.dispatch_codex(request);
    EXPECT_EQ(commands.size(), 1u);
}

// 场景:已信任的插件钩子(插件全局启用);工作区 A 的本机设置停用这个插件。
// 期望:会话目录在 A 里时钩子不执行(计入跳过);同一个管理器给 A 以外的目录派发时照常执行。
TEST(PluginHooks, WorkspaceDisableSkipsExecutionForThatWorkspace) {
    PluginTempDir dir("hooks-workspace");
    install_hook_plugin(dir, "v1", "run ${CLAUDE_PLUGIN_ROOT}/h.py");
    std::filesystem::create_directories(dir.root() / "a" / ".git");
    std::filesystem::create_directories(dir.root() / "b" / ".git");
    dir.write("a/.acecode/settings.local.json", R"({"enabledPlugins":{"hooky":false}})");
    plugins::ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::nullopt});
    HookTrustStore store;
    auto snapshot = load_hook_registry(isolated_options(dir), &store);
    trust_hook_definition(store, *plugin_hook(snapshot));
    snapshot = load_hook_registry(isolated_options(dir), &store);

    int runs = 0;
    HookManager manager(snapshot, HookProcessRunner{},
        [&runs](const std::string&, const std::string&, int, const std::string&, const HookEnvironment&) {
            ++runs;
            HookProcessResult result;
            result.started = true;
            result.exit_code = 0;
            return result;
        });
    HookDispatchRequest request;
    request.event_name = "Stop";
    request.cwd = path_to_utf8(dir.root() / "a");
    manager.dispatch_codex(request);
    EXPECT_EQ(runs, 0);
    request.cwd = path_to_utf8(dir.root() / "b");
    manager.dispatch_codex(request);
    EXPECT_EQ(runs, 1);
}
