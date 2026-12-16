#pragma once

#include "config/config.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace acecode {

struct OpencodeCommandInfo {
    std::string name;
    std::string description;
    std::string agent;
    std::string model;
    std::string variant;
    bool subtask = false;
    bool has_subtask = false;
    std::string template_text;
    std::filesystem::path source_path;
    // 插件命令:按 Claude Code 的规则展开参数($ARGUMENTS / $ARGUMENTS[0] / $0,
    // 没有占位符时在末尾追加 "ARGUMENTS: ...")。
    bool claude_arguments = false;
    std::string plugin;
    std::string argument_hint;
};

struct ParsedSlashCommand {
    std::string name;
    std::string args;
};

struct OpencodeCommandExpansionOptions {
    bool wrap_subtask_prompt = true;
};

std::vector<std::filesystem::path> opencode_command_config_roots(
    const AppConfig& config,
    const std::string& working_dir);

std::vector<OpencodeCommandInfo> load_opencode_commands_from_config_roots(
    const std::vector<std::filesystem::path>& config_roots);

// ACECode 自己的命令目录 <数据目录>/commands(设置 > 迁移把 Claude Code 命令与 Codex 提示词写在这里):
// 只读 markdown 命令文件,不受 OpenCode 兼容开关影响;data_dir 为空时取当前数据目录。
std::vector<OpencodeCommandInfo> load_acecode_commands(const std::string& data_dir = {});

std::vector<OpencodeCommandInfo> load_opencode_commands(
    const AppConfig& config,
    const std::string& working_dir);

std::optional<OpencodeCommandInfo> find_opencode_command(
    const AppConfig& config,
    const std::string& working_dir,
    const std::string& name);

std::optional<ParsedSlashCommand> parse_opencode_slash_command(
    const std::string& input);

std::string expand_opencode_command_template(
    const OpencodeCommandInfo& command,
    const std::string& raw_args);

// 已启用插件提供的命令(名字带「插件名:」前缀),按 working_dir 所在工作区的分层计算启用;
// 进程快照未开启时为空。
std::vector<OpencodeCommandInfo> load_plugin_commands(const std::string& working_dir = {});

// Claude Code 的参数替换规则:$ARGUMENTS[N] 与 $N 从 0 开始,$ARGUMENTS 是整串参数;
// 模板里一个占位符都没有时,在末尾追加 "ARGUMENTS: <参数>"。
std::string expand_claude_command_template(const std::string& templ,
                                           const std::string& raw_args);

std::string build_opencode_subtask_prompt(
    const OpencodeCommandInfo& command,
    const std::string& expanded_prompt);

std::string expand_opencode_command(
    const OpencodeCommandInfo& command,
    const std::string& raw_args,
    const OpencodeCommandExpansionOptions& options = {});

bool is_web_reserved_builtin_command(const std::string& name);

} // namespace acecode
