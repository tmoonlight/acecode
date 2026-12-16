#pragma once

// 配置类迁移项:模型、MCP、全局指令、技能、命令、钩子(只展示「已生效」)。
// 扫描函数只读来源;apply_file_item 只写 ACECode 自己的目录(全局指令文件、
// <数据目录>/skills、<数据目录>/commands),模型与 MCP 由调用方走现有的配置写入路径。

#include "migration_types.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>

namespace acecode::migration {

void scan_claude_config(const MigrationEnvironment& env,
                        const MigrationTargetState& target,
                        bool reuse_external_skills,
                        MigrationScan& scan);
void scan_codex_config(const MigrationEnvironment& env,
                       const MigrationTargetState& target,
                       bool reuse_external_skills,
                       MigrationScan& scan);
void scan_opencode_config(const MigrationEnvironment& env,
                          const MigrationTargetState& target,
                          bool reuse_external_skills,
                          MigrationScan& scan);

// ---- 构造迁移项(三个来源共用) ----

// payload 是 POST /api/models 的请求体格式;name 撞名时自动加来源后缀。
MigrationItem make_model_item(const std::string& source,
                              nlohmann::json draft,
                              const std::string& detail,
                              const MigrationTargetState& target);

// server 是 Claude 格式的 MCP 条目(type/command/args/env/url/headers)。
MigrationItem make_mcp_item(const std::string& source,
                            const std::string& name,
                            const nlohmann::json& server,
                            const std::string& origin,
                            const MigrationTargetState& target);

MigrationItem make_instructions_item(const std::string& source,
                                     const std::filesystem::path& file,
                                     const MigrationEnvironment& env);

// claude_arguments:命令模板按 Claude Code 的参数规则展开($ARGUMENTS[0] / $0 从 0 开始)。
MigrationItem make_command_item(const std::string& source,
                                const std::string& name,
                                const std::filesystem::path& file,
                                bool claude_arguments,
                                const MigrationEnvironment& env);

// 把一个技能根目录下的技能逐个列出:active=true 时只展示「已生效」,否则可复制。
void add_skill_items(const std::string& source,
                     const std::filesystem::path& root,
                     bool active,
                     const MigrationEnvironment& env,
                     const MigrationTargetState& target,
                     MigrationScan& scan);

// 「ACECode 已经在直接读」的一条汇总说明(技能目录、命令目录、钩子文件)。
MigrationItem make_active_item(const std::string& source,
                               const std::string& kind,
                               const std::filesystem::path& path,
                               const std::string& detail,
                               const MigrationEnvironment& env);

// ---- 执行 ----

std::filesystem::path acecode_commands_dir(const MigrationEnvironment& env);
std::filesystem::path acecode_skills_dir(const MigrationEnvironment& env);
std::filesystem::path acecode_global_instructions_file(const MigrationEnvironment& env);

// 执行指令 / 技能 / 命令三类迁移项;其它类型返回 failed。
ItemOutcome apply_file_item(const MigrationItem& item, const MigrationEnvironment& env);

// 从 Claude 格式的 MCP 条目得到 ACECode 的 MCP 条目;失败返回 null。
nlohmann::json translate_mcp_entry(const std::string& name, const nlohmann::json& server);

// 给 Claude Code 命令文件加上 arguments: claude 头,保留原有 frontmatter。
std::string mark_claude_arguments(const std::string& content);

} // namespace acecode::migration
