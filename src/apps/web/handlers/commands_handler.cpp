#include "commands_handler.hpp"

#include "skills/opencode_command.hpp"
#include "config/config.hpp"
#include "skills/skill_init.hpp"
#include "skills/skill_activation.hpp"
#include "skills/skill_scan_cache.hpp"
#include "utils/utf8_path.hpp"
#include "skills/skill_registry.hpp"
#include "utils/encoding.hpp"

#include <algorithm>
#include <unordered_set>

namespace acecode::web {

namespace {

// 把 SkillRegistry 的 list() 结果合并到 collected,按 name 去重(first-wins)。
void merge_skills(std::vector<SkillMetadata>& collected,
                  std::unordered_set<std::string>& seen,
                  const std::vector<SkillMetadata>& src) {
    for (const auto& s : src) {
        if (s.name.empty() || seen.count(s.name)) continue;
        seen.insert(s.name);
        collected.push_back(s);
    }
}

void initialize_global_skill_registry(SkillRegistry& registry,
                                      const AppConfig& cfg) {
    registry.set_scan_roots(global_skill_scan_roots(cfg));
    registry.set_disabled(std::unordered_set<std::string>(
        cfg.skills.disabled.begin(), cfg.skills.disabled.end()));
    if (cfg.skills.allowed) {
        registry.set_allowed(std::unordered_set<std::string>(
            cfg.skills.allowed->begin(), cfg.skills.allowed->end()));
    } else {
        registry.set_allowed(std::nullopt);
    }
}

} // namespace

nlohmann::json build_commands_payload(const SkillRegistry& global_skills,
                                        const std::optional<std::string>& workspace_cwd,
                                        const AppConfig* cfg) {
    nlohmann::json out;

    // Builtin 白名单:与 src/commands/init_command.cpp / builtin_commands.cpp
    // 中的描述保持一致。新增/修改命令描述时
    // grep "init_command" 与 "compact" 同步。
    nlohmann::json builtins = nlohmann::json::array();
    builtins.push_back({
        {"name", "init"},
        {"description", "Analyze this codebase and generate (or improve) AGENTS.md"},
    });
    builtins.push_back({
        {"name", "compact"},
        {"description", "Compress conversation history"},
    });
    builtins.push_back({
        {"name", "feedback"},
        {"description", "Send feedback with current-session desktop and daemon diagnostics"},
    });
    builtins.push_back({
        {"name", "goal"},
        {"description", "Create, view, pause, resume, edit, or clear the thread goal"},
    });
    builtins.push_back({
        {"name", "plan"},
        {"description", "Enter plan mode or start planning a described task"},
    });
    builtins.push_back({
        {"name", "lsp"},
        {"description", "Show LSP server status (connected/broken/not installed)"},
    });
    builtins.push_back({
        {"name", "sandbox"},
        {"description", "Show the bash sandbox status, or /sandbox off|on for this session"},
    });
    builtins.push_back({
        {"name", "memory"},
        {"description", "List, view, edit or forget memory; flush memory summarization; turn memory off/on for this session"},
    });
    builtins.push_back({
        {"name", "swarm"},
        {"description", "Show or switch swarm mode: /swarm star|mesh|off"},
    });
    builtins.push_back({{"name", "advisor"}, {"description", "Choose a second model for advice"}});
    out["builtins"] = std::move(builtins);

    // workspace_cwd 三态:
    //   nullopt  = 旧客户端未给 workspace,保持只返回 builtins;
    //   nonempty = 真实 workspace,返回项目 commands + 项目/全局 skills;
    //   empty    = 显式无工作区,commands 只有全局启用的插件命令,skills 只有全局的。
    if (workspace_cwd && cfg) {
        auto commands = workspace_cwd->empty()
            ? load_plugin_commands()
            : load_opencode_commands(*cfg, *workspace_cwd);
        std::sort(commands.begin(), commands.end(),
                  [](const OpencodeCommandInfo& a, const OpencodeCommandInfo& b) {
                      return a.name < b.name;
                  });
        nlohmann::json command_arr = nlohmann::json::array();
        for (const auto& c : commands) {
            if (is_web_reserved_builtin_command(c.name)) continue;
            nlohmann::json item{
                {"name", ensure_utf8(c.name)},
                {"description", ensure_utf8(c.description)},
                {"subtask", c.subtask},
            };
            if (!c.plugin.empty()) item["plugin"] = c.plugin;
            command_arr.push_back(std::move(item));
        }
        out["commands"] = std::move(command_arr);

        // 工作区注册表和全局注册表的扫描根大半重合,各根只走一遍。
        SkillScanScope skill_scan;
        std::vector<SkillMetadata> entries;
        std::unordered_set<std::string> seen;
        // 斜杠菜单按来源分组(项目技能排最前),归属规则与设置 > 技能同一份。
        // 无工作区时没有项目根,全部归全局。
        std::unordered_set<std::string> project_root_keys;

        SkillRegistry ws_reg;
        if (workspace_cwd->empty()) {
            initialize_global_skill_registry(ws_reg, *cfg);
        } else {
            initialize_skill_registry(ws_reg, *cfg, *workspace_cwd);
            project_root_keys = skill_root_keys(project_skill_scan_roots(*cfg, *workspace_cwd));
        }
        merge_skills(entries, seen, ws_reg.list());
        if (!workspace_cwd->empty()) {
            merge_skills(entries, seen, global_skills.list());
        }

        std::sort(entries.begin(), entries.end(),
                  [](const SkillMetadata& a, const SkillMetadata& b) {
                      return a.name < b.name;
                  });
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& s : entries) {
            nlohmann::json item{
                {"name", ensure_utf8(s.name)},
                {"description", ensure_utf8(s.description)},
                {"path", path_to_utf8_generic(s.skill_md_path)},
                {"mention", build_skill_invocation_hint(s, {})},
                {"source", skill_source(s, project_root_keys)},
            };
            if (!s.plugin.empty()) item["plugin"] = s.plugin;
            arr.push_back(std::move(item));
        }
        out["skills"] = std::move(arr);
    }

    return out;
}

} // namespace acecode::web
