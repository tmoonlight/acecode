#pragma once

// 设置 > 迁移:从 Claude Code / Codex / OpenCode 一次性搬到 ACECode。
// 扫描只读来源目录,产出「迁移项」清单;执行时按项写入 ACECode 已有的落点
// (模型、MCP、全局指令、技能、命令、会话)。来源工具的文件一律不改。
// 全文见 docs/settings-migration.md。

#include "config/saved_models.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace acecode::migration {

// 所有来源与目标路径集中在这里,测试换成临时目录即可。
struct MigrationEnvironment {
    std::string home;                       // USERPROFILE / HOME
    std::string claude_home;                // CLAUDE_CONFIG_DIR 或 ~/.claude
    std::string claude_json;                // ~/.claude.json(用户级 MCP)
    std::vector<std::string> claude_desktop_configs;  // claude_desktop_config.json 候选
    std::string codex_home;                 // CODEX_HOME 或 ~/.codex
    std::string opencode_config_dir;        // ~/.config/opencode
    std::string opencode_data_dir;          // ~/.local/share/opencode(auth.json)
    std::vector<std::string> opencode_databases;
    std::string acecode_data_dir;           // 技能 / 命令 / 迁移记录
    std::string acecode_home;               // ~/.acecode(全局指令)
    std::string temp_dir;                   // 系统临时目录:这里面的会话放进「无工作区」
    std::int64_t now_ms = 0;
};

MigrationEnvironment default_migration_environment();

inline constexpr const char* kSourceClaude = "claude";
inline constexpr const char* kSourceCodex = "codex";
inline constexpr const char* kSourceOpencode = "opencode";

bool is_known_source(const std::string& source);

// 状态:ready 可迁移;exists ACECode 里已有同名 / 同一项;active ACECode 已经直接在读;
// imported 以前迁过;unavailable 搬不了(reason 说明原因)。
struct MigrationItem {
    std::string id;
    std::string kind;    // model | mcp | instructions | skill | command | session
    std::string name;
    std::string detail;
    std::string status = "ready";
    std::string reason;
    bool selected = false;
    bool secret = false;
    // 会话专用
    std::string cwd;
    // workspace = 放进已登记的项目;new_project = 会新登记一个项目(project 是它的文件夹);
    // no_workspace = 临时 / 草稿目录里的对话,放进「无工作区」。
    std::string placement;
    std::string project;
    std::int64_t updated_ms = 0;
    bool archived = false;
    bool recent = false;
    // 执行用的内部数据,绝不序列化给页面(模型条目里有密钥)。
    nlohmann::json payload;
};

struct MigrationScan {
    std::string source;
    bool detected = false;
    std::string root;
    std::vector<MigrationItem> items;
    std::vector<std::string> warnings;  // 只写日志
};

// 判断「已存在」用的 ACECode 现状。
struct MigrationTargetState {
    std::vector<ModelProfile> saved_models;
    std::set<std::string> mcp_server_names;
    std::set<std::string> skill_names;     // 全局扫描根里已经能看到的技能
    std::set<std::string> registered_project_keys;  // 已登记项目文件夹的 path_compare_key
    // OpenCode 会话的去重记录按项目存放,由调用方告诉扫描器一个目录对应的会话目录。
    std::function<std::string(const std::string& cwd)> project_dir_for_cwd;
};

struct ScanOptions {
    // 会话默认勾选的范围:最近 recent_days 天,每个项目最多 per_project 条。
    int recent_days = 30;
    int per_project = 50;
};

struct ItemOutcome {
    std::string id;
    std::string name;
    std::string kind;
    std::string outcome;  // migrated | skipped | failed
    std::string reason;
    std::string session_id;
};

// 一次执行:配置类在请求里写完,会话在后台逐个导入,页面轮询进度。
struct MigrationJob {
    std::string job_id;
    std::string source;
    std::string state = "running";  // running | complete
    int total = 0;
    int done = 0;
    std::string current;
    std::vector<ItemOutcome> results;
};

nlohmann::json item_to_json(const MigrationItem& item);
nlohmann::json job_to_json(const MigrationJob& job);
nlohmann::json outcome_to_json(const ItemOutcome& outcome);

} // namespace acecode::migration
