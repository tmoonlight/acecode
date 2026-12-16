#include "migration_scan.hpp"
#include "config_items.hpp"
#include "migration_util.hpp"
#include "session_import.hpp"

#include "utils/utf8_path.hpp"

#include <algorithm>
#include <map>

namespace acecode::migration {

bool source_detected(const std::string& source, const MigrationEnvironment& env, std::string* root) {
    auto found = [root, &env](const std::string& path) {
        if (root) *root = display_path(path, env.home);
        return true;
    };
    if (source == kSourceClaude) {
        if (directory_exists(env.claude_home)) return found(env.claude_home);
        if (file_exists(path_from_utf8(env.claude_json))) return found(env.claude_json);
        return false;
    }
    if (source == kSourceCodex) {
        return directory_exists(env.codex_home) ? found(env.codex_home) : false;
    }
    if (source == kSourceOpencode) {
        if (directory_exists(env.opencode_config_dir)) return found(env.opencode_config_dir);
        for (const auto& db : env.opencode_databases) {
            if (file_exists(path_from_utf8(db))) return found(db);
        }
        return false;
    }
    return false;
}

MigrationScan scan_migration_source(const std::string& source,
                                    const MigrationEnvironment& env,
                                    const MigrationTargetState& target,
                                    bool reuse_external_skills,
                                    const ScanOptions& options) {
    MigrationScan scan;
    scan.source = source;
    scan.detected = source_detected(source, env, &scan.root);
    if (!scan.detected) return scan;

    // 配置与会话分开兜底:别人机器上一份写坏的文件不能让整个来源什么都列不出来。
    try {
        if (source == kSourceClaude) scan_claude_config(env, target, reuse_external_skills, scan);
        else if (source == kSourceCodex) scan_codex_config(env, target, reuse_external_skills, scan);
        else if (source == kSourceOpencode) scan_opencode_config(env, target, reuse_external_skills, scan);
    } catch (const std::exception& e) {
        scan.warnings.push_back(std::string("config scan failed: ") + e.what());
    }
    try {
        if (source == kSourceClaude) scan_claude_sessions(env, scan);
        else if (source == kSourceCodex) scan_codex_sessions(env, scan);
        else if (source == kSourceOpencode) scan_opencode_sessions(env, target, scan);
    } catch (const std::exception& e) {
        scan.warnings.push_back(std::string("session scan failed: ") + e.what());
    }
    apply_session_placement(scan, env, target, source != kSourceOpencode);
    mark_recent_sessions(scan, options, env.now_ms);

    static const std::map<std::string, int> order = {
        {"model", 0}, {"mcp", 1}, {"instructions", 2}, {"skill", 3},
        {"command", 4}, {"hook", 5}, {"session", 6},
    };
    std::stable_sort(scan.items.begin(), scan.items.end(), [](const MigrationItem& a, const MigrationItem& b) {
        const auto ka = order.count(a.kind) ? order.at(a.kind) : 99;
        const auto kb = order.count(b.kind) ? order.at(b.kind) : 99;
        if (ka != kb) return ka < kb;
        if (a.kind == "session") return a.updated_ms > b.updated_ms;
        return false;
    });
    // 同一 id 只保留第一条(例如同名 MCP 同时出现在两个配置文件里)。
    std::vector<MigrationItem> unique;
    std::map<std::string, bool> seen;
    for (auto& item : scan.items) {
        if (seen.count(item.id)) continue;
        seen[item.id] = true;
        unique.push_back(std::move(item));
    }
    scan.items = std::move(unique);
    return scan;
}

} // namespace acecode::migration
