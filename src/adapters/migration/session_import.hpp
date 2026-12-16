#pragma once

// 会话迁移:列出三个来源的会话、转换成 ACECode 消息、写进目标项目的会话目录。
// Claude Code / Codex 的去重记录在 <数据目录>/migrations/session-imports.json;
// OpenCode 沿用侧栏「从 OpenCode 导入」那份按项目存放的记录,两个入口互认。

#include "migration_types.hpp"

#include "llm/llm_provider.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace acecode::migration {

struct SessionImportTarget {
    std::string cwd;
    std::string project_dir;
    // 放进「无工作区」时给出:按新会话 id 算出它自己的目录(规则归会话宿主,由调用方传入)。
    std::function<std::string(const std::string& session_id)> no_workspace_cwd;
};

struct SessionPlacement {
    bool no_workspace = false;
    std::string root;  // 项目文件夹;worktree 里的会话归到主仓库
};

// 草稿 / 临时目录(系统临时目录、AppData 下、Claude 桌面版 scratch-workspaces、
// Codex 桌面版 Documents/Codex/<日期>/)里的对话放进「无工作区」;
// .claude / .codex / .acecode 的 worktrees/<名> 归到主仓库。
SessionPlacement place_session_folder(const std::string& cwd, const MigrationEnvironment& env);

// 给扫描出的会话填 placement / project,并按项目文件夹重新判断能不能迁。
// allow_no_workspace=false(OpenCode)时一律按项目放。
void apply_session_placement(MigrationScan& scan,
                             const MigrationEnvironment& env,
                             const MigrationTargetState& target,
                             bool allow_no_workspace);

struct ImportedSessionInfo {
    std::string source;
    std::string source_id;
    std::string title;
    std::int64_t created_ms = 0;
    std::int64_t updated_ms = 0;
    bool archived = false;
};

class SessionLedger {
public:
    static SessionLedger load(const MigrationEnvironment& env);
    // 记录存在且 ACECode 那边的会话文件还在,才算迁过。
    bool imported(const std::string& source, const std::string& source_id) const;
    static void append(const MigrationEnvironment& env,
                       const ImportedSessionInfo& info,
                       const std::string& source_path,
                       const std::string& project_dir,
                       const std::string& session_id);

private:
    struct Entry {
        std::string source;
        std::string source_id;
        std::string project_dir;
        std::string session_id;
    };
    std::vector<Entry> entries_;
};

// 工具调用与结果配对:没结果的调用补一条占位结果,找不到调用的结果丢掉。
void repair_tool_pairs(std::vector<ChatMessage>& messages);

// 写入会话文件与元数据,返回新会话 id;失败抛异常。
// project_dir_out:实际写入的会话目录(放进「无工作区」时是新算出来的)。
std::string write_imported_session(const SessionImportTarget& target,
                                   const std::vector<ChatMessage>& messages,
                                   const ImportedSessionInfo& info,
                                   std::string* project_dir_out = nullptr);

// 最近 recent_days 天、每个项目最多 per_project 条标为默认勾选。
void mark_recent_sessions(MigrationScan& scan, const ScanOptions& options, std::int64_t now_ms);

void scan_claude_sessions(const MigrationEnvironment& env, MigrationScan& scan);
void scan_codex_sessions(const MigrationEnvironment& env, MigrationScan& scan);
void scan_opencode_sessions(const MigrationEnvironment& env,
                            const MigrationTargetState& target,
                            MigrationScan& scan);

struct ConvertedSession {
    std::vector<ChatMessage> messages;
    std::string title;
};

ConvertedSession convert_claude_session_file(const std::string& path);
ConvertedSession convert_codex_rollout_file(const std::string& path);
// rollout 已被 Codex 压缩(.jsonl.zst)或删掉时,从 thread_history_N.sqlite 的 thread_items 转换。
ConvertedSession convert_codex_thread_items(const std::string& database, const std::string& thread_id);

ItemOutcome import_session_item(const MigrationItem& item,
                                const SessionImportTarget& target,
                                const MigrationEnvironment& env);

} // namespace acecode::migration
