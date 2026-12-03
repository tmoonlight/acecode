#include "plugin_install/bundled_plugins.hpp"

#include "plugin_install/plugin_install.hpp"
#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_manifest.hpp"
#include "plugins/plugin_store.hpp"
#include "skills/default_skill_seeder.hpp"
#include "utils/encoding.hpp"
#include "utils/logger.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <system_error>

namespace acecode::plugins {

namespace fs = std::filesystem;

std::optional<fs::path> find_bundled_plugins_dir(const std::string& argv0_dir) {
    const std::string env = getenv_utf8("ACECODE_BUNDLED_PLUGINS_DIR");
    std::error_code ec;
    if (!env.empty() && fs::is_directory(path_from_utf8(env), ec)) return path_from_utf8(env);
    auto skills_dir = find_default_skill_seed_dir(argv0_dir);
    if (!skills_dir) return std::nullopt;
    const fs::path plugins_dir = skills_dir->parent_path() / "plugins";
    if (!fs::is_directory(plugins_dir, ec)) return std::nullopt;
    return plugins_dir;
}

BundledReconcileResult reconcile_bundled_plugins(const std::string& data_dir,
                                                 const fs::path& bundled_dir) {
    BundledReconcileResult result;
    std::error_code ec;
    std::vector<fs::path> roots;
    for (fs::directory_iterator it(bundled_dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_directory(ec)) roots.push_back(it->path());
    }
    std::sort(roots.begin(), roots.end());
    const auto state = read_plugin_store(data_dir);
    for (const auto& root : roots) {
        auto manifest = load_plugin_manifest(root);
        if (manifest.has_error()) {
            result.errors.push_back(path_to_utf8(root.filename()) + ": invalid bundled plugin");
            continue;
        }
        const std::string& name = manifest.manifest->name;
        if (std::find(state.dismissed_bundled.begin(), state.dismissed_bundled.end(), name) !=
            state.dismissed_bundled.end()) {
            continue;
        }
        const auto existing = std::find_if(state.plugins.begin(), state.plugins.end(),
                                           [&name](const InstalledPlugin& p) { return p.name == name; });
        if (existing != state.plugins.end()) {
            if (existing->source_type != "bundled") continue;      // 用户自己装的同名插件,不动
            if (existing->version == manifest.manifest->version &&
                fs::is_directory(path_from_utf8(existing->install_path), ec)) {
                continue;
            }
        }
        InstallRequest request;
        request.source_type = "bundled";
        request.source_ref = name;
        auto outcome = install_plugin_from_directory(data_dir, root, request);
        if (!outcome.ok) {
            result.errors.push_back(name + ": " + outcome.error);
            continue;
        }
        (existing != state.plugins.end() ? result.updated : result.installed).push_back(name);
    }
    return result;
}

void reconcile_bundled_plugins_on_startup(const std::string& argv0_dir) {
    const std::string data_dir = get_acecode_dir();
    if (data_dir.empty()) return;
    remove_orphaned_plugin_versions(data_dir);
    auto bundled = find_bundled_plugins_dir(argv0_dir);
    if (!bundled) {
        LOG_INFO("[plugins] no bundled plugins folder found");
        return;
    }
    const auto result = reconcile_bundled_plugins(data_dir, *bundled);
    for (const auto& name : result.installed) LOG_INFO("[plugins] installed bundled plugin " + name);
    for (const auto& name : result.updated) LOG_INFO("[plugins] updated bundled plugin " + name);
    for (const auto& error : result.errors) LOG_WARN("[plugins] bundled plugin skipped: " + error);
}

void initialize_process_plugins(const ProcessPluginStartup& startup) {
    if (startup.reconcile_bundled) reconcile_bundled_plugins_on_startup(startup.argv0_dir);
    ProcessPluginCatalogOptions options;
    options.data_dir = get_acecode_dir();
    options.dev_dirs = startup.dev_dirs;
    options.mcp_allow = startup.mcp_allow;
    options.default_cwd = startup.cwd;
    enable_process_plugin_catalog(std::move(options));
}

} // namespace acecode::plugins
