// 三个来源的配置类扫描:模型接口、MCP、全局指令、技能、命令、钩子。
// 只读来源文件;登录状态(Claude 订阅登录、Codex 的 ChatGPT 登录)一律不迁。

#include "config_items.hpp"
#include "migration_util.hpp"
#include "mini_toml.hpp"

#include "utils/encoding.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>
#include <set>

namespace fs = std::filesystem;

namespace acecode::migration {

namespace {

using nlohmann::json;

std::string json_string(const json& obj, const char* key) {
    if (!obj.is_object()) return {};
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) return {};
    return it->get<std::string>();
}

json object_field(const json& obj, const char* key) {
    if (!obj.is_object()) return json::object();
    const auto it = obj.find(key);
    return it != obj.end() && it->is_object() ? *it : json::object();
}

// 用户把某个服务器写成 enabled = false 时不列;字段缺失或类型不对按启用处理。
bool explicitly_disabled(const json& server) {
    if (!server.is_object()) return false;
    const auto it = server.find("enabled");
    return it != server.end() && it->is_boolean() && !it->get<bool>();
}

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    std::size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    return s.substr(start);
}

std::string ensure_v1(std::string base) {
    base = trim(base);
    while (!base.empty() && base.back() == '/') base.pop_back();
    if (base.size() >= 3 && base.compare(base.size() - 3, 3, "/v1") == 0) return base;
    return base + "/v1";
}

void add_unique(std::vector<std::string>& list, const std::string& value) {
    if (value.empty()) return;
    if (std::find(list.begin(), list.end(), value) == list.end()) list.push_back(value);
}

// mcpServers 表(Claude 写法)逐个转成迁移项;同名只取第一次出现的。
void add_mcp_table(const std::string& source,
                   const json& table,
                   const std::string& origin,
                   const MigrationTargetState& target,
                   std::set<std::string>& seen,
                   MigrationScan& scan) {
    if (!table.is_object()) return;
    for (auto it = table.begin(); it != table.end(); ++it) {
        if (!seen.insert(it.key()).second) continue;
        scan.items.push_back(make_mcp_item(source, it.key(), it.value(), origin, target));
    }
}

void add_markdown_commands(const std::string& source,
                           const fs::path& root,
                           bool recursive,
                           bool claude_arguments,
                           const MigrationEnvironment& env,
                           MigrationScan& scan) {
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return;
    std::vector<fs::path> files;
    auto consider = [&files](const fs::directory_entry& entry) {
        std::error_code e;
        if (!entry.is_regular_file(e)) return;
        std::string ext = path_to_utf8(entry.path().extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (ext == ".md") files.push_back(entry.path());
    };
    if (recursive) {
        for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            consider(*it);
        }
    } else {
        for (const auto& entry : fs::directory_iterator(root, ec)) {
            if (ec) break;
            consider(entry);
        }
    }
    std::sort(files.begin(), files.end());
    for (const auto& file : files) {
        std::error_code rel_ec;
        fs::path rel = fs::relative(file, root, rel_ec);
        if (rel_ec || rel.empty()) continue;
        std::string name = path_to_utf8_generic(rel);
        if (name.size() > 3) name.resize(name.size() - 3);
        if (name.empty() || name[0] == '.') continue;
        scan.items.push_back(make_command_item(source, name, file, claude_arguments, env));
    }
}

// ---------------- Claude Code ----------------

void scan_claude_models(const MigrationEnvironment& env,
                        const MigrationTargetState& target,
                        MigrationScan& scan) {
    const fs::path home = path_from_utf8(env.claude_home);
    json settings = read_json_file(home / "settings.json").value_or(json::object());
    json local = read_json_file(home / "settings.local.json").value_or(json::object());
    json vars = json::object();
    for (const json* doc : {&settings, &local}) {
        if (doc->is_object() && doc->contains("env") && (*doc)["env"].is_object()) {
            for (auto it = (*doc)["env"].begin(); it != (*doc)["env"].end(); ++it) {
                if (it.value().is_string()) vars[it.key()] = it.value();
            }
        }
    }
    const std::string base = json_string(vars, "ANTHROPIC_BASE_URL");
    std::string key = json_string(vars, "ANTHROPIC_AUTH_TOKEN");
    if (key.empty()) key = json_string(vars, "ANTHROPIC_API_KEY");
    if (base.empty() && key.empty()) return;

    std::vector<std::string> models;
    add_unique(models, json_string(vars, "ANTHROPIC_MODEL"));
    std::string configured = json_string(local, "model");
    if (configured.empty()) configured = json_string(settings, "model");
    // "opus" / "sonnet" 这类别名不是模型 id,迁不过去。
    if (configured.find('-') != std::string::npos) add_unique(models, configured);
    add_unique(models, json_string(vars, "ANTHROPIC_DEFAULT_OPUS_MODEL"));
    add_unique(models, json_string(vars, "ANTHROPIC_DEFAULT_SONNET_MODEL"));
    add_unique(models, json_string(vars, "ANTHROPIC_DEFAULT_HAIKU_MODEL"));
    if (models.empty()) models.push_back("claude-sonnet-5-5");

    const std::string base_url = base.empty() ? std::string("https://api.anthropic.com/v1") : ensure_v1(base);
    for (const auto& model : models) {
        json draft = {
            {"name", model}, {"provider", "anthropic"}, {"model", model},
            {"base_url", base_url}, {"api_key", key}, {"endpoint_mode", "base_url"},
        };
        scan.items.push_back(make_model_item(kSourceClaude, std::move(draft), {}, target));
    }
}

} // namespace

void scan_claude_config(const MigrationEnvironment& env,
                        const MigrationTargetState& target,
                        bool reuse_external_skills,
                        MigrationScan& scan) {
    const fs::path home = path_from_utf8(env.claude_home);
    scan_claude_models(env, target, scan);

    std::set<std::string> seen_mcp;
    if (auto doc = read_json_file(path_from_utf8(env.claude_json)); doc && doc->is_object()) {
        if (doc->contains("mcpServers")) {
            add_mcp_table(kSourceClaude, (*doc)["mcpServers"],
                          display_path(env.claude_json, env.home), target, seen_mcp, scan);
        }
    }
    for (const auto& candidate : env.claude_desktop_configs) {
        auto doc = read_json_file(path_from_utf8(candidate));
        if (!doc || !doc->is_object() || !doc->contains("mcpServers")) continue;
        add_mcp_table(kSourceClaude, (*doc)["mcpServers"], display_path(candidate, env.home),
                      target, seen_mcp, scan);
    }

    if (file_exists(home / "CLAUDE.md")) {
        scan.items.push_back(make_instructions_item(kSourceClaude, home / "CLAUDE.md", env));
    }
    add_skill_items(kSourceClaude, home / "skills", reuse_external_skills, env, target, scan);
    add_markdown_commands(kSourceClaude, home / "commands", true, true, env, scan);
}

// ---------------- Codex ----------------

namespace {

struct CodexProviderRef {
    std::string provider_id;
    std::string model;
};

void scan_codex_models(const MigrationEnvironment& env,
                       const MigrationTargetState& target,
                       const json& config,
                       MigrationScan& scan) {
    const json providers = object_field(config, "model_providers");
    if (providers.empty()) return;
    std::vector<CodexProviderRef> refs;
    auto add_ref = [&providers, &refs](const std::string& provider, const std::string& model) {
        if (provider.empty() || model.empty() || !providers.contains(provider) ||
            !providers[provider].is_object()) {
            return;
        }
        for (const auto& r : refs) {
            if (r.provider_id == provider && r.model == model) return;
        }
        refs.push_back({provider, model});
    };
    add_ref(json_string(config, "model_provider"), json_string(config, "model"));
    if (config.contains("profiles") && config["profiles"].is_object()) {
        for (auto it = config["profiles"].begin(); it != config["profiles"].end(); ++it) {
            std::string provider = json_string(it.value(), "model_provider");
            if (provider.empty()) provider = json_string(config, "model_provider");
            add_ref(provider, json_string(it.value(), "model"));
        }
    }
    for (const auto& ref : refs) {
        const json& p = providers[ref.provider_id];
        const std::string base_url = trim(json_string(p, "base_url"));
        if (base_url.empty()) continue;
        std::string key = json_string(p, "experimental_bearer_token");
        const std::string env_key = json_string(p, "env_key");
        if (key.empty() && !env_key.empty()) key = getenv_utf8(env_key.c_str());
        json draft = {
            {"name", ref.model}, {"provider", "openai"}, {"model", ref.model},
            {"base_url", base_url}, {"api_key", key}, {"endpoint_mode", "base_url"},
            {"api_protocol", json_string(p, "wire_api") == "responses" ? "responses" : "chat_completions"},
        };
        std::string label = json_string(p, "name");
        if (label.empty()) label = ref.provider_id;
        scan.items.push_back(make_model_item(kSourceCodex, std::move(draft), label, target));
    }
    (void)env;
}

// Codex 的 [mcp_servers.x] 转成 Claude 写法再交给共用翻译。
json codex_mcp_to_claude(const json& server) {
    json out = json::object();
    if (!server.is_object()) return out;
    if (server.contains("url") && server["url"].is_string()) {
        out["type"] = "http";
        out["url"] = server["url"];
        json headers = json::object();
        if (server.contains("http_headers") && server["http_headers"].is_object()) {
            for (auto it = server["http_headers"].begin(); it != server["http_headers"].end(); ++it) {
                if (it.value().is_string()) headers[it.key()] = it.value();
            }
        }
        const std::string token_env = json_string(server, "bearer_token_env_var");
        if (!token_env.empty()) {
            const std::string token = getenv_utf8(token_env.c_str());
            if (!token.empty()) headers["Authorization"] = "Bearer " + token;
        }
        if (!headers.empty()) out["headers"] = headers;
    } else {
        out["command"] = server.value("command", json(""));
        if (server.contains("args")) out["args"] = server["args"];
        if (server.contains("env")) out["env"] = server["env"];
    }
    return out;
}

} // namespace

void scan_codex_config(const MigrationEnvironment& env,
                       const MigrationTargetState& target,
                       bool reuse_external_skills,
                       MigrationScan& scan) {
    const fs::path home = path_from_utf8(env.codex_home);
    json config = json::object();
    if (auto text = read_text_file(home / "config.toml", 8u * 1024u * 1024u)) {
        config = parse_toml_document(*text, &scan.warnings);
    }
    scan_codex_models(env, target, config, scan);

    if (config.contains("mcp_servers") && config["mcp_servers"].is_object()) {
        std::set<std::string> seen;
        for (auto it = config["mcp_servers"].begin(); it != config["mcp_servers"].end(); ++it) {
            if (!seen.insert(it.key()).second) continue;
            if (explicitly_disabled(it.value())) continue;
            scan.items.push_back(make_mcp_item(kSourceCodex, it.key(), codex_mcp_to_claude(it.value()),
                                               display_path(path_to_utf8(home / "config.toml"), env.home),
                                               target));
        }
    }

    // AGENTS.override.md 存在时 Codex 用它代替 AGENTS.md。
    const fs::path override_file = home / "AGENTS.override.md";
    const fs::path agents_file = home / "AGENTS.md";
    if (file_exists(override_file)) {
        scan.items.push_back(make_instructions_item(kSourceCodex, override_file, env));
    } else if (file_exists(agents_file)) {
        scan.items.push_back(make_instructions_item(kSourceCodex, agents_file, env));
    }

    add_skill_items(kSourceCodex, home / "skills", false, env, target, scan);
    add_skill_items(kSourceCodex, path_from_utf8(env.home) / ".agents" / "skills",
                    reuse_external_skills, env, target, scan);
    add_markdown_commands(kSourceCodex, home / "prompts", false, false, env, scan);

    if (file_exists(home / "hooks.json")) {
        scan.items.push_back(make_active_item(kSourceCodex, "hook", home / "hooks.json", {}, env));
    }
}

// ---------------- OpenCode ----------------

namespace {

// opencode.json 里的 "{env:VAR}" 引用。
std::string resolve_opencode_value(const std::string& value) {
    if (value.rfind("{env:", 0) == 0 && value.size() > 6 && value.back() == '}') {
        return getenv_utf8(value.substr(5, value.size() - 6).c_str());
    }
    return value;
}

std::string builtin_base_url(const std::string& provider_id) {
    static const std::map<std::string, std::string> known = {
        {"anthropic", "https://api.anthropic.com/v1"},
        {"openai", "https://api.openai.com/v1"},
        {"deepseek", "https://api.deepseek.com/v1"},
        {"openrouter", "https://openrouter.ai/api/v1"},
        {"moonshotai", "https://api.moonshot.ai/v1"},
        {"moonshotai-cn", "https://api.moonshot.cn/v1"},
        {"zhipuai", "https://open.bigmodel.cn/api/paas/v4"},
    };
    const auto it = known.find(provider_id);
    return it == known.end() ? std::string{} : it->second;
}

json load_opencode_config(const MigrationEnvironment& env) {
    const fs::path dir = path_from_utf8(env.opencode_config_dir);
    for (const char* name : {"opencode.json", "opencode.jsonc", "config.json"}) {
        if (auto doc = read_json_file(dir / name); doc && doc->is_object()) return *doc;
    }
    return json::object();
}

void scan_opencode_models(const MigrationEnvironment& env,
                          const MigrationTargetState& target,
                          const json& config,
                          MigrationScan& scan) {
    json auth = read_json_file(path_from_utf8(env.opencode_data_dir) / "auth.json").value_or(json::object());
    if (!auth.is_object()) auth = json::object();
    json providers = json::object();
    for (const char* key : {"provider", "providers"}) {
        if (config.contains(key) && config[key].is_object()) {
            for (auto it = config[key].begin(); it != config[key].end(); ++it) providers[it.key()] = it.value();
        }
    }
    std::map<std::string, std::vector<std::string>> wanted;
    for (auto it = providers.begin(); it != providers.end(); ++it) {
        const json& p = it.value();
        if (p.contains("models") && p["models"].is_object()) {
            for (auto m = p["models"].begin(); m != p["models"].end(); ++m) {
                add_unique(wanted[it.key()], m.key());
            }
        }
    }
    // 顶层 "model": "provider/model" 是默认模型,哪怕 provider 段里没列也要带上。
    for (const char* key : {"model", "small_model"}) {
        const std::string ref = json_string(config, key);
        const auto slash = ref.find('/');
        if (slash != std::string::npos && slash > 0) {
            add_unique(wanted[ref.substr(0, slash)], ref.substr(slash + 1));
        }
    }
    for (const auto& [provider_id, models] : wanted) {
        const json p = object_field(providers, provider_id.c_str());
        const json options = object_field(p, "options");
        std::string base_url = resolve_opencode_value(json_string(options, "baseURL"));
        if (base_url.empty()) base_url = builtin_base_url(provider_id);
        if (base_url.empty()) continue;
        std::string key = resolve_opencode_value(json_string(options, "apiKey"));
        if (key.empty()) key = json_string(object_field(auth, provider_id.c_str()), "key");
        const std::string npm = json_string(p, "npm");
        const bool anthropic = npm.find("anthropic") != std::string::npos ||
                               (npm.empty() && provider_id == "anthropic");
        std::string label = json_string(p, "name");
        if (label.empty()) label = provider_id;
        for (const auto& model : models) {
            json draft = {
                {"name", model}, {"provider", anthropic ? "anthropic" : "openai"}, {"model", model},
                {"base_url", anthropic ? ensure_v1(base_url) : trim(base_url)},
                {"api_key", key}, {"endpoint_mode", "base_url"},
            };
            scan.items.push_back(make_model_item(kSourceOpencode, std::move(draft), label, target));
        }
    }
}

// OpenCode 的 mcp 段:local 是 command 数组,remote 是 url。
json opencode_mcp_to_claude(const json& server) {
    json out = json::object();
    if (!server.is_object()) return out;
    const std::string type = json_string(server, "type");
    if (type == "remote" || server.contains("url")) {
        out["type"] = "http";
        out["url"] = json_string(server, "url");
        if (server.contains("headers") && server["headers"].is_object()) {
            json headers = json::object();
            for (auto it = server["headers"].begin(); it != server["headers"].end(); ++it) {
                if (it.value().is_string()) headers[it.key()] = resolve_opencode_value(it.value().get<std::string>());
            }
            out["headers"] = headers;
        }
        return out;
    }
    if (server.contains("command") && server["command"].is_array() && !server["command"].empty()) {
        const json& cmd = server["command"];
        out["command"] = cmd[0].is_string() ? cmd[0] : json("");
        json args = json::array();
        for (std::size_t i = 1; i < cmd.size(); ++i) {
            if (cmd[i].is_string()) args.push_back(cmd[i]);
        }
        out["args"] = args;
    } else if (server.contains("command") && server["command"].is_string()) {
        out["command"] = server["command"];
    }
    for (const char* key : {"environment", "env"}) {
        if (server.contains(key) && server[key].is_object()) {
            json vars = json::object();
            for (auto it = server[key].begin(); it != server[key].end(); ++it) {
                if (it.value().is_string()) vars[it.key()] = resolve_opencode_value(it.value().get<std::string>());
            }
            out["env"] = vars;
        }
    }
    return out;
}

} // namespace

void scan_opencode_config(const MigrationEnvironment& env,
                          const MigrationTargetState& target,
                          bool reuse_external_skills,
                          MigrationScan& scan) {
    const fs::path dir = path_from_utf8(env.opencode_config_dir);
    const json config = load_opencode_config(env);
    scan_opencode_models(env, target, config, scan);

    if (config.contains("mcp") && config["mcp"].is_object()) {
        std::set<std::string> seen;
        for (auto it = config["mcp"].begin(); it != config["mcp"].end(); ++it) {
            if (!seen.insert(it.key()).second) continue;
            if (explicitly_disabled(it.value())) continue;
            scan.items.push_back(make_mcp_item(kSourceOpencode, it.key(), opencode_mcp_to_claude(it.value()),
                                               display_path(path_to_utf8(dir), env.home), target));
        }
    }

    if (file_exists(dir / "AGENTS.md")) {
        scan.items.push_back(make_instructions_item(kSourceOpencode, dir / "AGENTS.md", env));
    }
    for (const char* sub : {"skills", "skill"}) {
        add_skill_items(kSourceOpencode, dir / sub, reuse_external_skills, env, target, scan);
    }
    // 命令目录:ACECode 打开兼容开关时直接读,否则复制过来。
    for (const char* sub : {"commands", "command"}) {
        const fs::path root = dir / sub;
        std::error_code ec;
        if (!fs::is_directory(root, ec)) continue;
        if (reuse_external_skills) {
            std::size_t count = 0;
            for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
                 !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                std::error_code e;
                if (it->is_regular_file(e) && path_to_utf8(it->path().extension()) == ".md") ++count;
            }
            if (count > 0) {
                scan.items.push_back(make_active_item(kSourceOpencode, "command", root,
                                                      std::to_string(count), env));
            }
        } else {
            add_markdown_commands(kSourceOpencode, root, true, false, env, scan);
        }
    }
}

} // namespace acecode::migration
