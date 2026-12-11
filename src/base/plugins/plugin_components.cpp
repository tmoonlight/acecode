#include "plugins/plugin_components.hpp"

#include "utils/frontmatter.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <system_error>

namespace acecode::plugins {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr std::uintmax_t kMaxJsonBytes = 1024 * 1024;
constexpr std::uintmax_t kMaxMarkdownBytes = 256 * 1024;
constexpr int kMaxCommandDepth = 4;
constexpr std::size_t kMaxComponentsPerKind = 500;

void add_diag(std::vector<ManifestDiagnostic>& out,
              const std::string& severity,
              const std::string& code,
              const std::string& message) {
    out.push_back({severity, code, message});
}

std::optional<std::string> read_text(const fs::path& path, std::uintmax_t limit) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec || size > limit) return std::nullopt;
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::ostringstream buffer;
    buffer << in.rdbuf();
    std::string text = buffer.str();
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    // frontmatter 解析只认 LF。
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    return text;
}

std::optional<json> read_json(const fs::path& path,
                              std::vector<ManifestDiagnostic>& diags,
                              const std::string& label) {
    auto text = read_text(path, kMaxJsonBytes);
    if (!text) {
        add_diag(diags, "error", "FILE_UNREADABLE", label + " cannot be read or is larger than 1 MiB");
        return std::nullopt;
    }
    json value = json::parse(*text, nullptr, false);
    if (value.is_discarded()) {
        add_diag(diags, "error", "FILE_BAD_JSON", label + " is not valid JSON");
        return std::nullopt;
    }
    return value;
}

// 清单有问题时只给警告:插件其余部分照常安装,通道不会出现。
std::optional<PluginChannel> read_channel_manifest(const fs::path& path,
                                                   const fs::path& plugin_root,
                                                   std::vector<ManifestDiagnostic>& diags) {
    const std::string label = kPluginChannelManifestFile;
    const auto reject = [&diags, &label](const std::string& reason) {
        add_diag(diags, "warning", "CHANNEL_MANIFEST_INVALID", label + ": " + reason);
        return std::optional<PluginChannel>{};
    };
    auto text = read_text(path, 64 * 1024);
    if (!text) return reject("cannot be read or is larger than 64 KiB");
    const json doc = json::parse(*text, nullptr, false);
    if (!doc.is_object()) return reject("is not a JSON object");
    if (doc.value("schema", std::string{}) != kPluginChannelManifestSchema) {
        return reject(std::string("schema must be ") + kPluginChannelManifestSchema);
    }
    const auto text_field = [&doc](const char* key) {
        const auto it = doc.find(key);
        return it != doc.end() && it->is_string() ? it->get<std::string>() : std::string{};
    };
    PluginChannel channel;
    channel.name = text_field("name");
    channel.label = text_field("label");
    channel.command = text_field("command");
    channel.manifest = path;
    if (channel.name.empty() || channel.label.empty() || channel.command.empty()) {
        return reject("name, label and command are required");
    }
#ifdef _WIN32
    // Windows 上实际启动的是 commandWindows(写了的话),预览与检查都按它来。
    if (const std::string windows = text_field("commandWindows"); !windows.empty()) channel.command = windows;
#endif
    if (const auto args = doc.find("args"); args != doc.end() && args->is_array()) {
        for (const auto& arg : *args) {
            if (arg.is_string()) channel.args.push_back(arg.get<std::string>());
        }
    }
    fs::path program = path_from_utf8(channel.command);
    if (program.is_relative()) program = plugin_root / program;
    std::error_code ec;
    if (!fs::is_regular_file(program, ec)) return reject("command does not point to a file: " + channel.command);
    return channel;
}

bool is_hidden_or_vendor(const fs::path& name) {
    const std::string text = path_to_utf8(name);
    return text.empty() || text.front() == '.' || text == "node_modules";
}

std::string relative_label(const fs::path& root, const fs::path& path) {
    std::error_code ec;
    const auto rel = fs::relative(path, root, ec);
    return ec ? path_to_utf8_generic(path) : path_to_utf8_generic(rel);
}

void add_skill_dir(const fs::path& dir,
                   std::vector<PluginSkill>& out,
                   std::set<std::string>& seen,
                   std::vector<ManifestDiagnostic>& diags) {
    const fs::path skill_md = dir / "SKILL.md";
    auto text = read_text(skill_md, kMaxMarkdownBytes);
    if (!text) {
        add_diag(diags, "warning", "SKILL_UNREADABLE",
                 "skipped a SKILL.md that cannot be read: " + path_to_utf8_generic(skill_md));
        return;
    }
    auto [fm, body] = parse_frontmatter(*text);
    std::string name = get_string(fm, "name");
    if (name.empty()) name = path_to_utf8(dir.filename());
    if (!seen.insert(name).second) {
        add_diag(diags, "warning", "SKILL_DUPLICATE", "skipped a duplicate skill name: " + name);
        return;
    }
    if (out.size() >= kMaxComponentsPerKind) return;
    out.push_back({name, dir});
}

void scan_skill_root(const fs::path& root,
                     std::vector<PluginSkill>& out,
                     std::set<std::string>& seen,
                     std::vector<ManifestDiagnostic>& diags) {
    std::error_code ec;
    if (fs::is_regular_file(root / "SKILL.md", ec)) {
        add_skill_dir(root, out, seen, diags);
        return;
    }
    if (!fs::is_directory(root, ec)) return;
    std::vector<fs::path> children;
    for (fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it->is_symlink(ec)) continue;
        if (it->is_directory(ec) && !is_hidden_or_vendor(it->path().filename())) {
            children.push_back(it->path());
        }
    }
    std::sort(children.begin(), children.end());
    for (const auto& child : children) {
        if (fs::is_regular_file(child / "SKILL.md", ec)) {
            add_skill_dir(child, out, seen, diags);
            continue;
        }
        // 也接受「分类/技能/SKILL.md」这一层(ACECode 自带技能的布局)。
        std::vector<fs::path> grandchildren;
        for (fs::directory_iterator it(child, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (it->is_symlink(ec)) continue;
            if (it->is_directory(ec) && fs::is_regular_file(it->path() / "SKILL.md", ec)) {
                grandchildren.push_back(it->path());
            }
        }
        std::sort(grandchildren.begin(), grandchildren.end());
        for (const auto& grandchild : grandchildren) add_skill_dir(grandchild, out, seen, diags);
    }
}

std::string command_name_from(const fs::path& root, const fs::path& file) {
    std::error_code ec;
    fs::path rel = fs::relative(file, root, ec);
    if (ec) rel = file.filename();
    rel.replace_extension();
    std::string name;
    for (const auto& part : rel) {
        if (!name.empty()) name += ':';
        name += path_to_utf8(part);
    }
    return name;
}

void add_command_file(const fs::path& root,
                      const fs::path& file,
                      std::vector<PluginCommand>& out,
                      std::set<std::string>& seen,
                      std::vector<ManifestDiagnostic>& diags) {
    auto text = read_text(file, kMaxMarkdownBytes);
    if (!text) {
        add_diag(diags, "warning", "COMMAND_UNREADABLE",
                 "skipped a command file that cannot be read: " + path_to_utf8_generic(file));
        return;
    }
    auto [fm, body] = parse_frontmatter(*text);
    PluginCommand command;
    command.name = command_name_from(root, file);
    if (command.name.empty() || !seen.insert(command.name).second) return;
    command.file = file;
    command.description = get_string(fm, "description");
    command.argument_hint = get_string(fm, "argument-hint");
    command.body = body;
    if (out.size() < kMaxComponentsPerKind) out.push_back(std::move(command));
}

void scan_command_root(const fs::path& root,
                       std::vector<PluginCommand>& out,
                       std::set<std::string>& seen,
                       std::vector<ManifestDiagnostic>& diags) {
    std::error_code ec;
    if (fs::is_regular_file(root, ec)) {
        add_command_file(root.parent_path(), root, out, seen, diags);
        return;
    }
    if (!fs::is_directory(root, ec)) return;
    std::vector<fs::path> files;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    for (fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec)) {
        if (it->is_symlink(ec)) {
            if (it->is_directory(ec)) it.disable_recursion_pending();
            continue;
        }
        if (it->is_directory(ec)) {
            if (is_hidden_or_vendor(it->path().filename()) || it.depth() >= kMaxCommandDepth) {
                it.disable_recursion_pending();
            }
            continue;
        }
        std::string ext = path_to_utf8(it->path().extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (ext == ".md" && path_to_utf8(it->path().filename()) != "SKILL.md") {
            files.push_back(it->path());
        }
    }
    std::sort(files.begin(), files.end());
    for (const auto& file : files) add_command_file(root, file, out, seen, diags);
}

void scan_agent_root(const fs::path& root,
                     std::vector<PluginAgent>& out,
                     std::set<std::string>& seen) {
    std::error_code ec;
    std::vector<fs::path> files;
    if (fs::is_regular_file(root, ec)) {
        files.push_back(root);
    } else if (fs::is_directory(root, ec)) {
        for (fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (it->is_symlink(ec) || !it->is_regular_file(ec)) continue;
            if (path_to_utf8(it->path().extension()) == ".md") files.push_back(it->path());
        }
    }
    std::sort(files.begin(), files.end());
    for (const auto& file : files) {
        auto text = read_text(file, kMaxMarkdownBytes);
        if (!text) continue;
        auto [fm, body] = parse_frontmatter(*text);
        PluginAgent agent;
        agent.name = get_string(fm, "name");
        if (agent.name.empty()) agent.name = path_to_utf8(file.stem());
        agent.description = get_string(fm, "description");
        agent.file = file;
        if (seen.insert(agent.name).second && out.size() < kMaxComponentsPerKind) {
            out.push_back(std::move(agent));
        }
    }
}

void merge_hook_events(const json& events, json& merged) {
    if (!events.is_object()) return;
    for (auto it = events.begin(); it != events.end(); ++it) {
        if (!it.value().is_array()) continue;
        json& target = merged[it.key()];
        if (!target.is_array()) target = json::array();
        for (const auto& group : it.value()) target.push_back(group);
    }
}

void merge_hooks_document(const json& document, json& merged) {
    if (!document.is_object()) return;
    if (document.contains("hooks") && document["hooks"].is_object()) {
        merge_hook_events(document["hooks"], merged);
    } else {
        merge_hook_events(document, merged);
    }
}

// "https://host/a/b?q" → ("https://host", "/a/b?q")
std::pair<std::string, std::string> split_url(const std::string& url) {
    const auto scheme = url.find("://");
    if (scheme == std::string::npos) return {url, ""};
    const auto path_start = url.find_first_of("/?#", scheme + 3);
    if (path_start == std::string::npos) return {url, ""};
    std::string path = url.substr(path_start);
    const auto hash = path.find('#');
    if (hash != std::string::npos) path.resize(hash);
    if (!path.empty() && path.front() == '?') path.insert(path.begin(), '/');
    return {url.substr(0, path_start), path};
}

json string_map(const json& value) {
    json out = json::object();
    if (!value.is_object()) return out;
    for (auto it = value.begin(); it != value.end(); ++it) {
        if (it.value().is_string()) {
            out[it.key()] = it.value();
        } else if (it.value().is_number() || it.value().is_boolean()) {
            out[it.key()] = it.value().dump();
        }
    }
    return out;
}

void merge_mcp_document(const json& document,
                        const std::string& label,
                        json& servers,
                        std::vector<ManifestDiagnostic>& diags) {
    if (!document.is_object()) {
        add_diag(diags, "warning", "MCP_NOT_OBJECT", label + " must contain an object");
        return;
    }
    const json* table = &document;
    if (document.contains("mcpServers") && document["mcpServers"].is_object()) {
        table = &document["mcpServers"];
    } else if (document.contains("mcp_servers") && document["mcp_servers"].is_object()) {
        table = &document["mcp_servers"];
    }
    for (auto it = table->begin(); it != table->end(); ++it) {
        if (servers.contains(it.key())) {
            add_diag(diags, "warning", "MCP_DUPLICATE",
                     "skipped a duplicate MCP server name: " + it.key());
            continue;
        }
        json translated = translate_mcp_server(it.key(), it.value(), diags);
        if (!translated.is_null()) servers[it.key()] = std::move(translated);
    }
}

} // namespace

json translate_mcp_server(const std::string& name,
                          const json& server,
                          std::vector<ManifestDiagnostic>& diags) {
    if (!server.is_object()) {
        add_diag(diags, "warning", "MCP_SERVER_TYPE", "MCP server \"" + name + "\" is not an object");
        return nullptr;
    }
    std::string transport;
    if (server.contains("transport") && server["transport"].is_string()) {
        transport = server["transport"].get<std::string>();
    } else if (server.contains("type") && server["type"].is_string()) {
        transport = server["type"].get<std::string>();
    } else if (server.contains("url")) {
        transport = "http";
    } else {
        transport = "stdio";
    }
    if (transport == "streamable-http" || transport == "streamableHttp") transport = "http";
    json out = json::object();
    if (transport == "stdio") {
        if (!server.contains("command") || !server["command"].is_string() ||
            server["command"].get<std::string>().empty()) {
            add_diag(diags, "warning", "MCP_NO_COMMAND",
                     "MCP server \"" + name + "\" has no command");
            return nullptr;
        }
        out["transport"] = "stdio";
        out["command"] = server["command"];
        json args = json::array();
        if (server.contains("args") && server["args"].is_array()) {
            for (const auto& arg : server["args"]) {
                if (arg.is_string()) args.push_back(arg);
                else if (arg.is_number() || arg.is_boolean()) args.push_back(arg.dump());
            }
        }
        out["args"] = std::move(args);
        if (server.contains("env")) out["env"] = string_map(server["env"]);
        if (server.contains("cwd")) {
            add_diag(diags, "warning", "MCP_CWD_IGNORED",
                     "MCP server \"" + name + "\" sets cwd, which ACECode ignores");
        }
    } else if (transport == "http" || transport == "sse") {
        if (!server.contains("url") || !server["url"].is_string()) {
            add_diag(diags, "warning", "MCP_NO_URL", "MCP server \"" + name + "\" has no url");
            return nullptr;
        }
        const std::string url = server["url"].get<std::string>();
        if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
            add_diag(diags, "warning", "MCP_BAD_URL",
                     "MCP server \"" + name + "\" url must start with http:// or https://");
            return nullptr;
        }
        auto [base, path] = split_url(url);
        out["transport"] = transport;
        out["url"] = base;
        if (!server.contains("sse_endpoint") && !path.empty()) out["sse_endpoint"] = path;
        if (server.contains("sse_endpoint") && server["sse_endpoint"].is_string()) {
            out["sse_endpoint"] = server["sse_endpoint"];
        }
        if (server.contains("headers")) out["headers"] = string_map(server["headers"]);
    } else {
        add_diag(diags, "warning", "MCP_TRANSPORT",
                 "MCP server \"" + name + "\" uses unsupported transport " + transport);
        return nullptr;
    }
    if (server.contains("timeout_seconds") && server["timeout_seconds"].is_number_integer()) {
        out["timeout_seconds"] = server["timeout_seconds"];
    }
    return out;
}

PluginComponents discover_plugin_components(const fs::path& plugin_root,
                                            const PluginManifest& manifest) {
    PluginComponents components;
    auto& diags = components.diagnostics;
    std::error_code ec;

    // 默认目录加上说明文件追加的路径;追加路径与默认目录相同(Codex 插件常写
    // "skills": "./skills/")时只扫一次,不报重复。
    const auto roots_for = [&plugin_root](const char* default_dir,
                                          const std::vector<std::string>& extra) {
        std::vector<fs::path> roots{(plugin_root / default_dir).lexically_normal()};
        for (const auto& rel : extra) {
            auto path = resolve_contained_path(plugin_root, rel);
            if (!path) continue;
            const fs::path normal = path->lexically_normal();
            const bool seen = std::any_of(roots.begin(), roots.end(), [&normal](const fs::path& r) {
                return r == normal || r.native() + fs::path::preferred_separator == normal.native();
            });
            if (!seen) roots.push_back(normal);
        }
        return roots;
    };

    std::set<std::string> skill_names;
    for (const auto& root : roots_for("skills", manifest.skill_paths)) {
        scan_skill_root(root, components.skills, skill_names, diags);
    }

    std::set<std::string> command_names;
    for (const auto& root : roots_for("commands", manifest.command_paths)) {
        scan_command_root(root, components.commands, command_names, diags);
    }

    std::set<std::string> agent_names;
    for (const auto& root : roots_for("agents", manifest.agent_paths)) {
        scan_agent_root(root, components.agents, agent_names);
    }

    json merged_hooks = json::object();
    std::vector<fs::path> hook_files;
    const fs::path default_hooks = plugin_root / "hooks" / "hooks.json";
    if (fs::is_regular_file(default_hooks, ec)) hook_files.push_back(default_hooks);
    for (const auto& rel : manifest.hooks_paths) {
        if (auto path = resolve_contained_path(plugin_root, rel)) {
            if (std::find(hook_files.begin(), hook_files.end(), *path) == hook_files.end()) {
                hook_files.push_back(*path);
            }
        }
    }
    for (const auto& file : hook_files) {
        if (auto doc = read_json(file, diags, relative_label(plugin_root, file))) {
            merge_hooks_document(*doc, merged_hooks);
            components.hook_files.push_back(file);
        }
    }
    if (manifest.hooks_inline) merge_hooks_document(*manifest.hooks_inline, merged_hooks);
    if (!merged_hooks.empty()) components.hooks = json{{"hooks", merged_hooks}};

    const fs::path default_mcp = plugin_root / ".mcp.json";
    std::vector<fs::path> mcp_files;
    if (fs::is_regular_file(default_mcp, ec)) mcp_files.push_back(default_mcp);
    for (const auto& rel : manifest.mcp_paths) {
        auto path = resolve_contained_path(plugin_root, rel);
        if (!path) continue;
        const std::string ext = path_to_utf8(path->extension());
        if (ext == ".mcpb" || ext == ".dxt") {
            add_diag(diags, "warning", "MCP_BUNDLE_UNSUPPORTED",
                     "MCP bundle files (.mcpb / .dxt) are not supported: " + rel);
            continue;
        }
        if (std::find(mcp_files.begin(), mcp_files.end(), *path) == mcp_files.end()) {
            mcp_files.push_back(*path);
        }
    }
    for (const auto& file : mcp_files) {
        const std::string label = relative_label(plugin_root, file);
        if (auto doc = read_json(file, diags, label)) {
            merge_mcp_document(*doc, label, components.mcp_servers, diags);
        }
    }
    if (manifest.mcp_inline) {
        merge_mcp_document(*manifest.mcp_inline, "plugin.json mcpServers",
                           components.mcp_servers, diags);
    }

    for (const auto& spec : manifest.effects) {
        if (auto page = resolve_contained_path(plugin_root, spec.page)) {
            components.effects.push_back({spec, *page});
        }
    }

    const fs::path channel_manifest = plugin_root / kPluginChannelManifestFile;
    if (fs::is_regular_file(channel_manifest, ec)) {
        if (auto channel = read_channel_manifest(channel_manifest, plugin_root, diags)) {
            components.channels.push_back(std::move(*channel));
        }
    }
    return components;
}

} // namespace acecode::plugins
