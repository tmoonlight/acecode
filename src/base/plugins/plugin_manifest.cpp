#include "plugins/plugin_manifest.hpp"

#include "utils/utf8_path.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <sstream>
#include <system_error>
#include <unordered_set>

namespace acecode::plugins {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr std::size_t kMaxManifestBytes = 1024 * 1024;
constexpr int kMinEffectDurationMs = 500;
constexpr int kMaxEffectDurationMs = 15000;

void add_diag(std::vector<ManifestDiagnostic>& out,
              const std::string& severity,
              const std::string& code,
              const std::string& message) {
    out.push_back({severity, code, message});
}

std::string string_field(const json& obj, const char* key) {
    auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) return {};
    return it->get<std::string>();
}

bool is_lower_alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool valid_option_key(const std::string& key) {
    if (key.empty()) return false;
    const unsigned char first = static_cast<unsigned char>(key.front());
    if (!(std::isalpha(first) || key.front() == '_')) return false;
    return std::all_of(key.begin(), key.end(), [](char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return std::isalnum(u) || c == '_';
    });
}

bool valid_effect_name(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return is_lower_alnum(c) || c == '-';
    });
}

std::optional<std::string> read_small_file(const fs::path& path,
                                           std::string* error) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec) {
        if (error) *error = "cannot read file size";
        return std::nullopt;
    }
    if (size > kMaxManifestBytes) {
        if (error) *error = "manifest is larger than 1 MiB";
        return std::nullopt;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open file";
        return std::nullopt;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    std::string text = buffer.str();
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    return text;
}

// 组件路径字段:字符串或字符串数组。
void collect_path_list(const json& value,
                       const char* field,
                       const fs::path& root,
                       std::vector<std::string>& out,
                       std::vector<ManifestDiagnostic>& diags) {
    auto accept = [&](const json& item) {
        if (!item.is_string()) {
            add_diag(diags, "warning", "PATH_NOT_STRING",
                     std::string("ignored a non-string entry in \"") + field + "\"");
            return;
        }
        const std::string rel = item.get<std::string>();
        if (!resolve_contained_path(root, rel)) {
            add_diag(diags, "error", "PATH_OUTSIDE_PLUGIN",
                     std::string("\"") + field + "\" path must stay inside the plugin: " + rel);
            return;
        }
        out.push_back(rel);
    };
    if (value.is_string()) {
        accept(value);
    } else if (value.is_array()) {
        for (const auto& item : value) accept(item);
    } else if (!value.is_null()) {
        add_diag(diags, "warning", "PATH_FIELD_TYPE",
                 std::string("\"") + field + "\" must be a path or a list of paths");
    }
}

// hooks / mcpServers:路径、路径数组或内联对象。
void collect_path_or_inline(const json& value,
                            const char* field,
                            const fs::path& root,
                            std::vector<std::string>& paths,
                            std::optional<json>& inline_value,
                            std::vector<ManifestDiagnostic>& diags) {
    if (value.is_object()) {
        inline_value = value;
        return;
    }
    collect_path_list(value, field, root, paths, diags);
}

std::string author_text(const json& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_object()) return string_field(value, "name");
    return {};
}

std::string repository_text(const json& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_object()) return string_field(value, "url");
    return {};
}

void parse_user_config(const json& value,
                       PluginManifest& manifest,
                       std::vector<ManifestDiagnostic>& diags) {
    if (!value.is_object()) {
        add_diag(diags, "warning", "USER_CONFIG_TYPE", "\"userConfig\" must be an object");
        return;
    }
    static const std::unordered_set<std::string> kTypes = {
        "string", "number", "boolean", "directory", "file"};
    for (auto it = value.begin(); it != value.end(); ++it) {
        if (!valid_option_key(it.key())) {
            add_diag(diags, "warning", "USER_CONFIG_KEY",
                     "ignored option with an invalid key: " + it.key());
            continue;
        }
        if (!it.value().is_object()) {
            add_diag(diags, "warning", "USER_CONFIG_ENTRY",
                     "ignored option that is not an object: " + it.key());
            continue;
        }
        const json& entry = it.value();
        UserConfigOption option;
        option.key = it.key();
        option.type = string_field(entry, "type");
        if (!kTypes.count(option.type)) {
            add_diag(diags, "warning", "USER_CONFIG_OPTION_TYPE",
                     "option \"" + option.key + "\" has an unknown type; treated as string");
            option.type = "string";
        }
        option.title = string_field(entry, "title");
        option.description = string_field(entry, "description");
        option.required = entry.value("required", false);
        option.sensitive = entry.value("sensitive", false);
        option.multiple = entry.value("multiple", false);
        if (entry.contains("default")) option.default_value = entry["default"];
        if (entry.contains("min") && entry["min"].is_number()) option.min = entry["min"].get<double>();
        if (entry.contains("max") && entry["max"].is_number()) option.max = entry["max"].get<double>();
        if (option.title.empty()) option.title = option.key;
        if (option.sensitive) {
            add_diag(diags, "warning", "USER_CONFIG_SENSITIVE",
                     "option \"" + option.key +
                         "\" is sensitive; ACECode does not store sensitive plugin options yet");
        }
        manifest.user_config.push_back(std::move(option));
    }
}

void parse_effects(const json& value,
                   const fs::path& root,
                   PluginManifest& manifest,
                   std::vector<ManifestDiagnostic>& diags) {
    if (!value.is_array()) {
        add_diag(diags, "warning", "EFFECTS_TYPE", "\"effects\" must be a list");
        return;
    }
    for (const auto& entry : value) {
        if (!entry.is_object()) continue;
        EffectSpec effect;
        effect.name = string_field(entry, "name");
        effect.page = string_field(entry, "page");
        effect.option = string_field(entry, "option");
        if (!valid_effect_name(effect.name)) {
            add_diag(diags, "error", "EFFECT_NAME",
                     "effect name must use lowercase letters, digits and hyphens: " + effect.name);
            continue;
        }
        const auto page = resolve_contained_path(root, effect.page);
        std::error_code ec;
        if (!page || !fs::is_regular_file(*page, ec)) {
            add_diag(diags, "error", "EFFECT_PAGE",
                     "effect \"" + effect.name + "\" page is missing or outside the plugin");
            continue;
        }
        std::string ext = path_to_utf8(page->extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (ext != ".html" && ext != ".htm") {
            add_diag(diags, "error", "EFFECT_PAGE_TYPE",
                     "effect \"" + effect.name + "\" page must be an .html file");
            continue;
        }
        const json& on = entry.contains("on") ? entry["on"] : json("Stop");
        auto add_event = [&](const json& item) {
            if (!item.is_string()) return;
            const std::string event = item.get<std::string>();
            if (event == "Stop") {
                effect.events.push_back(event);
            } else {
                add_diag(diags, "warning", "EFFECT_EVENT",
                         "effect \"" + effect.name + "\" ignores unsupported event " + event);
            }
        };
        if (on.is_array()) {
            for (const auto& item : on) add_event(item);
        } else {
            add_event(on);
        }
        if (effect.events.empty()) {
            add_diag(diags, "error", "EFFECT_NO_EVENT",
                     "effect \"" + effect.name + "\" has no supported event");
            continue;
        }
        if (entry.contains("durationMs") && entry["durationMs"].is_number_integer()) {
            effect.duration_ms = entry["durationMs"].get<int>();
        }
        effect.duration_ms = std::clamp(effect.duration_ms,
                                        kMinEffectDurationMs, kMaxEffectDurationMs);
        manifest.effects.push_back(std::move(effect));
    }
}

void validate_effect_options(PluginManifest& manifest,
                             std::vector<ManifestDiagnostic>& diags) {
    for (auto& effect : manifest.effects) {
        if (effect.option.empty()) continue;
        const auto found = std::find_if(
            manifest.user_config.begin(), manifest.user_config.end(),
            [&effect](const UserConfigOption& option) { return option.key == effect.option; });
        if (found == manifest.user_config.end() || found->type != "boolean") {
            add_diag(diags, "error", "EFFECT_OPTION",
                     "effect \"" + effect.name + "\" option must name a boolean userConfig entry");
            effect.option.clear();
        }
    }
}

bool has_convention_layout(const fs::path& root) {
    std::error_code ec;
    for (const char* dir : {"skills", "commands", "agents"}) {
        if (fs::is_directory(root / dir, ec)) return true;
    }
    return fs::is_regular_file(root / "hooks" / "hooks.json", ec) ||
           fs::is_regular_file(root / ".mcp.json", ec);
}

bool agent_plugins_schema(const json& value) {
    const std::string schema = string_field(value, "$schema");
    return schema.rfind("https://agent-plugins.org/schemas/", 0) == 0;
}

} // namespace

const char* to_string(ManifestFormat format) {
    switch (format) {
        case ManifestFormat::AceCode: return "acecode";
        case ManifestFormat::Claude: return "claude";
        case ManifestFormat::Codex: return "codex";
        case ManifestFormat::AgentPlugins: return "agent-plugins";
        case ManifestFormat::Convention: return "convention";
    }
    return "convention";
}

bool ManifestLoadResult::has_error() const {
    if (!manifest) return true;
    return std::any_of(diagnostics.begin(), diagnostics.end(),
                       [](const ManifestDiagnostic& d) { return d.severity == "error"; });
}

bool is_valid_plugin_name(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    if (!(name.front() >= 'a' && name.front() <= 'z')) return false;
    if (name.back() == '-') return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return is_lower_alnum(c) || c == '-';
    });
}

bool is_reserved_plugin_name(const std::string& name) {
    static const std::array<const char*, 5> kReserved = {
        "btw", "side", "turn", "acecode", "inline"};
    return std::any_of(kReserved.begin(), kReserved.end(),
                       [&name](const char* reserved) { return name == reserved; });
}

std::string normalize_plugin_name(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    bool last_hyphen = false;
    for (char c : raw) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u) && u < 0x80) {
            out.push_back(static_cast<char>(std::tolower(u)));
            last_hyphen = false;
        } else if (!out.empty() && !last_hyphen) {
            out.push_back('-');
            last_hyphen = true;
        }
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    while (!out.empty() && !(out.front() >= 'a' && out.front() <= 'z')) out.erase(out.begin());
    if (out.size() > 64) out.resize(64);
    while (!out.empty() && out.back() == '-') out.pop_back();
    return is_valid_plugin_name(out) ? out : std::string{};
}

std::optional<fs::path> resolve_contained_path(const fs::path& plugin_root,
                                               const std::string& relative) {
    if (relative.empty()) return std::nullopt;
    std::string rel = relative;
    std::replace(rel.begin(), rel.end(), '\\', '/');
    while (rel.rfind("./", 0) == 0) rel.erase(0, 2);
    if (rel.empty() || rel == ".") return plugin_root;
    const fs::path rel_path = path_from_utf8(rel);
    if (rel_path.has_root_name() || rel_path.has_root_directory()) return std::nullopt;
    for (const auto& part : rel_path) {
        if (part == "..") return std::nullopt;
    }
    const fs::path candidate = (plugin_root / rel_path).lexically_normal();
    std::error_code ec;
    const fs::path canon_root = fs::weakly_canonical(plugin_root, ec);
    if (ec) return std::nullopt;
    const fs::path canon_candidate = fs::weakly_canonical(candidate, ec);
    if (ec) return std::nullopt;
    auto root_it = canon_root.begin();
    auto cand_it = canon_candidate.begin();
    for (; root_it != canon_root.end(); ++root_it, ++cand_it) {
        if (root_it->empty()) continue;
        if (cand_it == canon_candidate.end() || *root_it != *cand_it) return std::nullopt;
    }
    return candidate;
}

ManifestLoadResult parse_plugin_manifest_json(const json& value,
                                              ManifestFormat format,
                                              const fs::path& plugin_root,
                                              const std::string& fallback_name) {
    ManifestLoadResult result;
    if (!value.is_object()) {
        add_diag(result.diagnostics, "error", "MANIFEST_NOT_OBJECT",
                 "plugin.json must contain a JSON object");
        return result;
    }
    PluginManifest manifest;
    manifest.format = format;

    std::string name = string_field(value, "name");
    if (name.empty()) {
        if (format != ManifestFormat::Convention) {
            add_diag(result.diagnostics, "warning", "NAME_MISSING",
                     "plugin.json has no name; the folder name is used");
        }
        name = fallback_name;
    }
    if (!is_valid_plugin_name(name)) {
        const std::string normalized = normalize_plugin_name(name);
        if (normalized.empty()) {
            add_diag(result.diagnostics, "error", "NAME_INVALID",
                     "plugin name must use lowercase letters, digits and hyphens: " + name);
            return result;
        }
        add_diag(result.diagnostics, "warning", "NAME_NORMALIZED",
                 "plugin name \"" + name + "\" is used as \"" + normalized + "\"");
        name = normalized;
    }
    if (is_reserved_plugin_name(name)) {
        add_diag(result.diagnostics, "error", "NAME_RESERVED",
                 "plugin name is reserved by ACECode: " + name);
        return result;
    }
    manifest.name = name;
    manifest.version = string_field(value, "version");
    manifest.description = string_field(value, "description");
    if (value.contains("author")) manifest.author = author_text(value["author"]);
    manifest.homepage = string_field(value, "homepage");
    if (value.contains("repository")) manifest.repository = repository_text(value["repository"]);
    manifest.license = string_field(value, "license");
    if (value.contains("keywords") && value["keywords"].is_array()) {
        for (const auto& keyword : value["keywords"]) {
            if (keyword.is_string()) manifest.keywords.push_back(keyword.get<std::string>());
        }
    }
    if (format == ManifestFormat::AceCode) {
        manifest.display_name = string_field(value, "displayName");
    } else if (format == ManifestFormat::Codex && value.contains("interface") &&
               value["interface"].is_object()) {
        manifest.display_name = string_field(value["interface"], "displayName");
    }

    auto& diags = result.diagnostics;
    if (value.contains("skills")) collect_path_list(value["skills"], "skills", plugin_root, manifest.skill_paths, diags);
    if (value.contains("commands")) collect_path_list(value["commands"], "commands", plugin_root, manifest.command_paths, diags);
    if (value.contains("agents")) collect_path_list(value["agents"], "agents", plugin_root, manifest.agent_paths, diags);
    if (value.contains("hooks")) {
        collect_path_or_inline(value["hooks"], "hooks", plugin_root,
                               manifest.hooks_paths, manifest.hooks_inline, diags);
    }
    if (value.contains("mcpServers")) {
        collect_path_or_inline(value["mcpServers"], "mcpServers", plugin_root,
                               manifest.mcp_paths, manifest.mcp_inline, diags);
    }
    if (value.contains("userConfig")) parse_user_config(value["userConfig"], manifest, diags);
    if (format == ManifestFormat::AceCode && value.contains("effects")) {
        parse_effects(value["effects"], plugin_root, manifest, diags);
        validate_effect_options(manifest, diags);
    }
    for (const char* field : {"lspServers", "outputStyles", "channels", "apps", "dependencies"}) {
        if (value.contains(field)) manifest.ignored_fields.push_back(field);
    }
    result.manifest = std::move(manifest);
    return result;
}

ManifestLoadResult load_plugin_manifest(const fs::path& plugin_root) {
    struct Candidate {
        const char* relative;
        ManifestFormat format;
    };
    static const std::array<Candidate, 4> kCandidates = {{
        {".acecode-plugin/plugin.json", ManifestFormat::AceCode},
        {".claude-plugin/plugin.json", ManifestFormat::Claude},
        {".codex-plugin/plugin.json", ManifestFormat::Codex},
        {"plugin.json", ManifestFormat::AgentPlugins},
    }};
    const std::string fallback = normalize_plugin_name(path_to_utf8(plugin_root.filename()));
    std::error_code ec;
    for (const auto& candidate : kCandidates) {
        const fs::path path = plugin_root / path_from_utf8(candidate.relative);
        if (!fs::is_regular_file(path, ec)) continue;
        std::string error;
        auto text = read_small_file(path, &error);
        ManifestLoadResult result;
        if (!text) {
            add_diag(result.diagnostics, "error", "MANIFEST_UNREADABLE",
                     std::string(candidate.relative) + ": " + error);
            return result;
        }
        json value = json::parse(*text, nullptr, false);
        if (value.is_discarded()) {
            add_diag(result.diagnostics, "error", "MANIFEST_BAD_JSON",
                     std::string(candidate.relative) + " is not valid JSON");
            return result;
        }
        if (candidate.format == ManifestFormat::AgentPlugins && !agent_plugins_schema(value)) {
            continue; // 根目录的 plugin.json 只在声明了 Agent Plugins schema 时才算说明文件
        }
        result = parse_plugin_manifest_json(value, candidate.format, plugin_root, fallback);
        if (result.manifest) result.manifest->manifest_path = candidate.relative;
        return result;
    }
    ManifestLoadResult result;
    if (!has_convention_layout(plugin_root)) {
        add_diag(result.diagnostics, "error", "NO_MANIFEST",
                 "no plugin.json and no skills/, commands/, agents/, hooks/hooks.json or .mcp.json; "
                 "plugins that only provide LSP servers or output styles have nothing ACECode can load");
        return result;
    }
    return parse_plugin_manifest_json(json::object(), ManifestFormat::Convention,
                                      plugin_root, fallback);
}

} // namespace acecode::plugins
