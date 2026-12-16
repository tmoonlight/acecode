#include "config_items.hpp"
#include "migration_util.hpp"

#include "config/mcp_config.hpp"
#include "plugins/plugin_components.hpp"
#include "utils/atomic_file.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>

namespace fs = std::filesystem;

namespace acecode::migration {

namespace {

using nlohmann::json;

std::string source_label(const std::string& source) {
    if (source == kSourceClaude) return "Claude";
    if (source == kSourceCodex) return "Codex";
    if (source == kSourceOpencode) return "OpenCode";
    return source;
}

bool model_name_taken(const MigrationTargetState& target, const std::string& name) {
    return std::any_of(target.saved_models.begin(), target.saved_models.end(),
                       [&name](const ModelProfile& p) { return p.name == name; });
}

std::string url_host(const std::string& url) {
    const auto scheme = url.find("://");
    const std::size_t start = scheme == std::string::npos ? 0 : scheme + 3;
    const auto end = url.find_first_of("/?#", start);
    std::string host = url.substr(start, end == std::string::npos ? std::string::npos : end - start);
    const auto at = host.rfind('@');
    if (at != std::string::npos) host.erase(0, at + 1);
    return host;
}

const char* kInstructionsMarkerPrefix = "<!-- imported-from: ";

std::string instructions_marker(const std::string& source, const std::string& display) {
    return std::string(kInstructionsMarkerPrefix) + source + " " + display + " -->";
}

bool skill_dir(const fs::path& dir) {
    std::error_code ec;
    return fs::is_regular_file(dir / "SKILL.md", ec) && !ec;
}

void copy_tree(const fs::path& from, const fs::path& to) {
    fs::create_directories(to);
    for (auto it = fs::recursive_directory_iterator(from, fs::directory_options::skip_permission_denied);
         it != fs::recursive_directory_iterator(); ++it) {
        const fs::path rel = fs::relative(it->path(), from);
        const fs::path dest = to / rel;
        std::error_code ec;
        if (it->is_directory(ec)) {
            fs::create_directories(dest);
        } else if (it->is_regular_file(ec)) {
            fs::create_directories(dest.parent_path());
            fs::copy_file(it->path(), dest, fs::copy_options::skip_existing);
        }
    }
}

} // namespace

fs::path acecode_commands_dir(const MigrationEnvironment& env) {
    return path_from_utf8(env.acecode_data_dir) / "commands";
}

fs::path acecode_skills_dir(const MigrationEnvironment& env) {
    return path_from_utf8(env.acecode_data_dir) / "skills";
}

fs::path acecode_global_instructions_file(const MigrationEnvironment& env) {
    const fs::path home = path_from_utf8(env.acecode_home);
    // 与全局指令加载顺序一致:已有 AGENTS.md 就写它,否则沿用已有的 CLAUDE.md,都没有才新建 AGENTS.md。
    for (const char* name : {"AGENTS.md", "CLAUDE.md"}) {
        if (file_exists(home / name)) return home / name;
    }
    return home / "AGENTS.md";
}

MigrationItem make_model_item(const std::string& source,
                              json draft,
                              const std::string& detail,
                              const MigrationTargetState& target) {
    MigrationItem item;
    item.kind = "model";
    const std::string model = draft.value("model", std::string{});
    const std::string base_url = draft.value("base_url", std::string{});
    item.id = "model:" + draft.value("provider", std::string{}) + ":" + url_host(base_url) + ":" + model;
    item.detail = detail.empty() ? url_host(base_url) : detail;
    item.secret = !draft.value("api_key", std::string{}).empty();

    std::string name = draft.value("name", model);
    if (model_name_taken(target, name)) {
        const std::string base = name + " (" + source_label(source) + ")";
        name = base;
        for (int n = 2; model_name_taken(target, name) && n < 100; ++n) {
            name = base + " " + std::to_string(n);
        }
    }
    draft["name"] = name;
    item.name = name;

    const std::string endpoint = normalize_model_endpoint_identity(base_url);
    for (const auto& profile : target.saved_models) {
        if (profile.model == model &&
            normalize_model_endpoint_identity(profile.base_url) == endpoint) {
            item.status = "exists";
            break;
        }
    }
    if (item.status == "ready" && draft.value("api_key", std::string{}).empty()) {
        ModelProfile probe;
        probe.provider = draft.value("provider", std::string{});
        probe.base_url = base_url;
        if (!model_profile_allows_no_api_key(probe)) {
            item.status = "unavailable";
            item.reason = "no_key";
        }
    }
    // 带密钥的条目默认不勾,让用户自己决定要不要把密钥搬过来。
    item.selected = false;
    item.payload = std::move(draft);
    return item;
}

json translate_mcp_entry(const std::string& name, const json& server) {
    std::vector<plugins::ManifestDiagnostic> diags;
    json translated = plugins::translate_mcp_server(name, server, diags);
    if (translated.is_null()) return nullptr;
    try {
        require_valid_mcp_config(json{{name, translated}});
    } catch (const std::exception&) {
        return nullptr;
    }
    return translated;
}

MigrationItem make_mcp_item(const std::string& source,
                            const std::string& name,
                            const json& server,
                            const std::string& origin,
                            const MigrationTargetState& target) {
    (void)source;
    MigrationItem item;
    item.kind = "mcp";
    item.id = "mcp:" + name;
    item.name = name;
    json translated = translate_mcp_entry(name, server);
    if (translated.is_null()) {
        item.status = "unavailable";
        item.reason = "unsupported";
        item.detail = origin;
        return item;
    }
    // 只显示命令名或地址,参数、环境变量、请求头里可能有密钥。
    if (translated.value("transport", std::string{}) == "stdio") {
        item.detail = translated.value("command", std::string{});
    } else {
        item.detail = translated.value("url", std::string{}) +
                      translated.value("sse_endpoint", std::string{});
    }
    item.secret = (translated.contains("env") && !translated["env"].empty()) ||
                  (translated.contains("headers") && !translated["headers"].empty());
    if (target.mcp_server_names.count(name)) {
        item.status = "exists";
    } else {
        item.selected = true;
    }
    item.payload = std::move(translated);
    return item;
}

MigrationItem make_instructions_item(const std::string& source,
                                     const fs::path& file,
                                     const MigrationEnvironment& env) {
    MigrationItem item;
    item.kind = "instructions";
    const std::string path = path_to_utf8(file);
    const std::string display = display_path(path, env.home);
    item.id = "instructions:" + display;
    item.name = display;
    const auto text = read_text_file(file, 4u * 1024u * 1024u);
    std::string body = text ? *text : std::string{};
    while (!body.empty() && (body.back() == '\n' || body.back() == '\r' || body.back() == ' ')) body.pop_back();
    const std::string marker = instructions_marker(source, display);
    item.payload = {{"text", body}, {"marker", marker}};
    item.detail = display_path(path_to_utf8(acecode_global_instructions_file(env)), env.home);
    if (body.empty()) {
        item.status = "unavailable";
        item.reason = "empty";
        return item;
    }
    const auto existing = read_text_file(acecode_global_instructions_file(env));
    if (existing && existing->find(marker) != std::string::npos) {
        item.status = "imported";
        return item;
    }
    item.selected = true;
    return item;
}

std::string mark_claude_arguments(const std::string& content) {
    std::string text = content;
    if (text.rfind("---", 0) == 0) {
        const auto first_newline = text.find('\n');
        if (first_newline != std::string::npos) {
            const auto close = text.find("\n---", first_newline);
            const std::string head = text.substr(0, close == std::string::npos ? 0 : close);
            if (close != std::string::npos && head.find("\narguments:") == std::string::npos) {
                text.insert(first_newline + 1, "arguments: claude\n");
            }
            return text;
        }
    }
    return "---\narguments: claude\n---\n" + text;
}

MigrationItem make_command_item(const std::string& source,
                                const std::string& name,
                                const fs::path& file,
                                bool claude_arguments,
                                const MigrationEnvironment& env) {
    (void)source;
    MigrationItem item;
    item.kind = "command";
    item.id = "command:" + name;
    item.name = "/" + name;
    item.detail = display_path(path_to_utf8(file), env.home);
    item.payload = {{"file", path_to_utf8(file)}, {"name", name}, {"claude_arguments", claude_arguments}};
    if (file_exists(acecode_commands_dir(env) / (name + ".md"))) {
        item.status = "exists";
        return item;
    }
    item.selected = true;
    return item;
}

void add_skill_items(const std::string& source,
                     const fs::path& root,
                     bool active,
                     const MigrationEnvironment& env,
                     const MigrationTargetState& target,
                     MigrationScan& scan) {
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return;
    std::vector<fs::path> dirs;
    for (const auto& entry : fs::directory_iterator(root, ec)) {
        if (ec) break;
        const std::string name = path_to_utf8(entry.path().filename());
        if (name.empty() || name[0] == '.') continue;
        if (skill_dir(entry.path())) dirs.push_back(entry.path());
    }
    std::sort(dirs.begin(), dirs.end());
    if (active) {
        if (!dirs.empty()) {
            scan.items.push_back(make_active_item(source, "skill", root,
                                                  std::to_string(dirs.size()), env));
        }
        return;
    }
    for (const auto& dir : dirs) {
        const std::string name = path_to_utf8(dir.filename());
        MigrationItem item;
        item.kind = "skill";
        item.id = "skill:" + name;
        item.name = name;
        item.detail = display_path(path_to_utf8(dir), env.home);
        item.payload = {{"dir", path_to_utf8(dir)}, {"name", name}};
        if (target.skill_names.count(name) ||
            fs::exists(acecode_skills_dir(env) / dir.filename(), ec)) {
            item.status = "exists";
        } else {
            item.selected = true;
        }
        scan.items.push_back(std::move(item));
    }
}

MigrationItem make_active_item(const std::string& source,
                               const std::string& kind,
                               const fs::path& path,
                               const std::string& detail,
                               const MigrationEnvironment& env) {
    (void)source;
    MigrationItem item;
    item.kind = kind;
    const std::string display = display_path(path_to_utf8(path), env.home);
    item.id = kind + ":active:" + display;
    item.name = display;
    item.detail = detail;
    item.status = "active";
    return item;
}

ItemOutcome apply_file_item(const MigrationItem& item, const MigrationEnvironment& env) {
    ItemOutcome out;
    out.id = item.id;
    out.name = item.name;
    out.kind = item.kind;
    try {
        if (item.kind == "instructions") {
            const fs::path target = acecode_global_instructions_file(env);
            const std::string marker = item.payload.value("marker", std::string{});
            const std::string text = item.payload.value("text", std::string{});
            auto existing = read_text_file(target);
            std::string content = existing ? *existing : std::string{};
            if (content.find(marker) != std::string::npos) {
                out.outcome = "skipped";
                out.reason = "imported";
                return out;
            }
            if (!content.empty() && content.back() != '\n') content += "\n";
            if (!content.empty()) content += "\n";
            content += marker + "\n" + text + "\n";
            fs::create_directories(target.parent_path());
            if (!atomic_write_file(path_to_utf8(target), content)) {
                out.outcome = "failed";
                out.reason = "write_failed";
                return out;
            }
            out.outcome = "migrated";
            return out;
        }
        if (item.kind == "skill") {
            const fs::path from = path_from_utf8(item.payload.value("dir", std::string{}));
            const fs::path to = acecode_skills_dir(env) / path_from_utf8(item.payload.value("name", std::string{}));
            std::error_code ec;
            if (fs::exists(to, ec)) {
                out.outcome = "skipped";
                out.reason = "exists";
                return out;
            }
            copy_tree(from, to);
            out.outcome = "migrated";
            return out;
        }
        if (item.kind == "command") {
            const fs::path from = path_from_utf8(item.payload.value("file", std::string{}));
            const std::string name = item.payload.value("name", std::string{});
            const fs::path to = acecode_commands_dir(env) / path_from_utf8(name + ".md");
            if (file_exists(to)) {
                out.outcome = "skipped";
                out.reason = "exists";
                return out;
            }
            auto content = read_text_file(from, 4u * 1024u * 1024u);
            if (!content) {
                out.outcome = "failed";
                out.reason = "read_failed";
                return out;
            }
            const std::string text = item.payload.value("claude_arguments", false)
                ? mark_claude_arguments(*content) : *content;
            fs::create_directories(to.parent_path());
            if (!atomic_write_file(path_to_utf8(to), text)) {
                out.outcome = "failed";
                out.reason = "write_failed";
                return out;
            }
            out.outcome = "migrated";
            return out;
        }
        out.outcome = "failed";
        out.reason = "unsupported";
    } catch (const std::exception& e) {
        out.outcome = "failed";
        out.reason = e.what();
    }
    return out;
}

} // namespace acecode::migration
