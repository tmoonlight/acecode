#include "migration_types.hpp"
#include "migration_util.hpp"

#include "session/opencode_import.hpp"
#include "utils/encoding.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <chrono>
#include <filesystem>

namespace fs = std::filesystem;

namespace acecode::migration {

namespace {

std::string home_directory() {
#ifdef _WIN32
    std::string home = getenv_utf8("USERPROFILE");
#else
    std::string home = getenv_utf8("HOME");
#endif
    return home;
}

std::string join(const std::string& base, const char* child) {
    if (base.empty()) return {};
    return path_to_utf8(path_from_utf8(base) / child);
}

std::vector<std::string> claude_desktop_config_candidates(const std::string& home) {
    std::vector<std::string> out;
#ifdef _WIN32
    const std::string appdata = getenv_utf8("APPDATA");
    if (!appdata.empty()) out.push_back(path_to_utf8(path_from_utf8(appdata) / "Claude" / "claude_desktop_config.json"));
    // MSIX 安装的桌面版把 Roaming 重定向到包目录里。
    const std::string local = getenv_utf8("LOCALAPPDATA");
    if (!local.empty()) {
        std::error_code ec;
        const fs::path packages = path_from_utf8(local) / "Packages";
        if (fs::is_directory(packages, ec)) {
            for (const auto& entry : fs::directory_iterator(packages, ec)) {
                if (ec) break;
                const std::string name = path_to_utf8(entry.path().filename());
                if (name.rfind("Claude_", 0) != 0) continue;
                out.push_back(path_to_utf8(entry.path() / "LocalCache" / "Roaming" / "Claude" /
                                           "claude_desktop_config.json"));
            }
        }
    }
#elif defined(__APPLE__)
    if (!home.empty()) {
        out.push_back(path_to_utf8(path_from_utf8(home) / "Library" / "Application Support" /
                                   "Claude" / "claude_desktop_config.json"));
    }
#else
    const std::string xdg = getenv_utf8("XDG_CONFIG_HOME");
    const std::string base = !xdg.empty() ? xdg : join(home, ".config");
    if (!base.empty()) out.push_back(path_to_utf8(path_from_utf8(base) / "Claude" / "claude_desktop_config.json"));
#endif
    (void)home;
    return out;
}

} // namespace

MigrationEnvironment default_migration_environment() {
    MigrationEnvironment env;
    env.home = home_directory();

    const std::string claude_dir = getenv_utf8("CLAUDE_CONFIG_DIR");
    env.claude_home = !claude_dir.empty() ? claude_dir : join(env.home, ".claude");
    env.claude_json = !claude_dir.empty() ? join(claude_dir, ".claude.json") : join(env.home, ".claude.json");
    env.claude_desktop_configs = claude_desktop_config_candidates(env.home);

    const std::string codex_dir = getenv_utf8("CODEX_HOME");
    env.codex_home = !codex_dir.empty() ? codex_dir : join(env.home, ".codex");

    const std::string opencode_dir = getenv_utf8("OPENCODE_CONFIG_DIR");
    if (!opencode_dir.empty()) {
        env.opencode_config_dir = opencode_dir;
    } else {
        const std::string xdg = getenv_utf8("XDG_CONFIG_HOME");
        env.opencode_config_dir = !xdg.empty() ? join(xdg, "opencode")
                                               : path_to_utf8(path_from_utf8(env.home) / ".config" / "opencode");
    }
    const std::string xdg_data = getenv_utf8("XDG_DATA_HOME");
    env.opencode_data_dir = !xdg_data.empty() ? join(xdg_data, "opencode")
                                              : path_to_utf8(path_from_utf8(env.home) / ".local" / "share" / "opencode");
    env.opencode_databases = discover_opencode_database_candidates();

    env.acecode_data_dir = get_acecode_dir();
    env.acecode_home = join(env.home, ".acecode");
    std::error_code temp_ec;
    const auto temp = fs::temp_directory_path(temp_ec);
    if (!temp_ec) env.temp_dir = path_to_utf8(temp);
    env.now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return env;
}

bool is_known_source(const std::string& source) {
    return source == kSourceClaude || source == kSourceCodex || source == kSourceOpencode;
}

nlohmann::json item_to_json(const MigrationItem& item) {
    nlohmann::json j = {
        {"id", item.id},
        {"kind", item.kind},
        {"name", ensure_utf8(item.name)},
        {"detail", ensure_utf8(item.detail)},
        {"status", item.status},
        {"selected", item.selected},
    };
    if (!item.reason.empty()) j["reason"] = item.reason;
    if (item.secret) j["secret"] = true;
    if (item.kind == "session") {
        j["cwd"] = ensure_utf8(item.cwd);
        j["updated_at"] = item.updated_ms;
        j["archived"] = item.archived;
        j["recent"] = item.recent;
        if (!item.placement.empty()) j["placement"] = item.placement;
        if (!item.project.empty()) j["project"] = ensure_utf8(item.project);
    }
    return j;
}

nlohmann::json outcome_to_json(const ItemOutcome& outcome) {
    nlohmann::json j = {
        {"id", outcome.id},
        {"name", ensure_utf8(outcome.name)},
        {"kind", outcome.kind},
        {"outcome", outcome.outcome},
    };
    if (!outcome.reason.empty()) j["reason"] = ensure_utf8(outcome.reason);
    if (!outcome.session_id.empty()) j["session_id"] = outcome.session_id;
    return j;
}

nlohmann::json job_to_json(const MigrationJob& job) {
    nlohmann::json results = nlohmann::json::array();
    for (const auto& outcome : job.results) results.push_back(outcome_to_json(outcome));
    return {
        {"job_id", job.job_id},
        {"source", job.source},
        {"state", job.state},
        {"total", job.total},
        {"done", job.done},
        {"current", ensure_utf8(job.current)},
        {"results", std::move(results)},
    };
}

} // namespace acecode::migration
