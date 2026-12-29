#pragma once

// IM 内命令解析(纯逻辑)与中文提示文案(im-channels spec「IM 内命令」)。
// 识别的命令不会作为对话内容提交给模型;不认识的 /xxx 照普通文本处理(可能是技能命令)。
// 每个命令都有不超过两个字母的简写(/sessions = /s),简写与全名等价。

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace acecode::channels::core {

enum class CommandKind {
    None, Help, Status, Stop, New, Workspaces, Sessions, Resume, Model, Mode, Yolo, Effort, Approve, Deny, Question,
    // 与 Desktop 输入框相同的命令
    Compact, Init, Goal, Plan, Turn, Side, Lsp, Sandbox, Memory, Swarm,
    // IM 专有:技能列表、翻页、可引用会话列表(@ref)、回看最近几轮、回复发送方式
    Skills, More, RefList, History, Verbose
};

struct Command {
    CommandKind kind = CommandKind::None;
    std::string argument;  // 去掉命令名后的参数(已去两端空白)
    std::string error;     // 非空 = 用法错误,直接回复给用户
};

Command parse_command(const std::string& text);

// /help 里的一条命令(按 /help 的分组与顺序)。
struct CommandMenuEntry {
    CommandKind kind = CommandKind::None;
    std::string name;        // 全名,带斜杠(@ref 为 "@ref")
    std::string short_name;  // 简写;没有时为空
    std::string args;        // 显示用的参数
    std::string description;
    std::string group;       // 会话 / 执行 / 设置 / 确认
    bool needs_argument = false;
};
std::vector<CommandMenuEntry> command_menu();
// 已启用插件带来的一条指令(命令或技能),以 /插件名:名称 调用。
struct PluginCommandEntry {
    std::string name;         // 不带斜杠,如 "demo:fix"
    std::string args;         // 插件写的参数提示(argument-hint);可为空
    std::string description;
};
// /help 里最多列出的插件指令条数;其余的用 /skills 看。
constexpr std::size_t kMaxHelpPluginCommands = 20;
// 插件指令在 /help 文字与菜单卡片里的一条;名字、参数、说明来自第三方,折成一行并截短。
CommandMenuEntry plugin_menu_entry(const PluginCommandEntry& command);
// 超出条数上限时的提示;没超出时为空。
std::string plugin_commands_overflow(std::size_t count);

// 命令表里最多带的插件指令条数(一帧有大小上限,超了整张表都发不出去)。
constexpr std::size_t kMaxMenuPluginCommands = 200;
// 交给连接程序的命令表(set_commands,输入框打 / 的补全):/help、command_menu,最后是插件指令。
// 每条带 command(直接发送)或 fill(需要参数,放进输入框)。
nlohmann::json command_menu_json(const std::vector<PluginCommandEntry>& plugin_commands = {});

// 日志与提示里用的全名(带斜杠,@ref 为 "@ref")。
const char* command_name(CommandKind kind);
// 与 Desktop 同名、交给 daemon 内置命令执行的命令名(不带斜杠);其它命令返回空。
const char* builtin_command_name(CommandKind kind);

// 消息正文里的会话引用「@编号」:@ 前不是 ASCII 字母数字(或 . _ - @),后面是 1–6 位数字,
// 再往后不是 ASCII 字母数字。
struct SessionRefMention {
    std::size_t offset = 0;  // '@' 的字节位置
    std::size_t length = 0;  // 含 '@'
    std::size_t index = 0;   // 编号(1 起)
};
std::vector<SessionRefMention> find_session_ref_mentions(const std::string& text);

namespace texts {

// plugin_commands 非空时在最后多一组【插件】;为空时文字与没有插件时逐字相同。
std::string help(bool owner, const std::vector<PluginCommandEntry>& plugin_commands = {});
std::string help_owner_note();
std::string pairing_notice();
std::string owner_bound();
std::string unsupported_media(const std::string& kind);
std::string session_missing();
std::string no_binding();
std::string resume_denied();
std::string bound_elsewhere(const std::string& where);
std::string transferred_here(const std::string& title);
// 切走时原会话仍在执行:它转到后台,结束或停下等确认时在这里各提示一次。
std::string left_running(const std::string& title, const std::string& session_id, std::size_t waiting);
// outcome:completed / aborted / error(回合结束事件里的值)。
std::string background_finished(const std::string& title, const std::string& session_id, const std::string& outcome);
std::string background_waiting(const std::string& title, const std::string& session_id);
std::string new_session(const std::string& location);
std::string stop_requested();
std::string permission_prompt(const std::string& request_id, const std::string& tool, const std::string& args);
std::string permission_closed(const std::string& request_id, const std::string& choice);
std::string permission_unknown();
std::string permission_submitted(const std::string& request_id, bool approved);
std::string turn_failed(const std::string& reason);
std::string input_rejected();
std::string model_switched(const std::string& name);
std::string model_unknown(const std::string& name, const std::vector<std::string>& names);

} // namespace texts

} // namespace acecode::channels::core
