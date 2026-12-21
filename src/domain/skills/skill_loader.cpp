#include "skill_loader.hpp"

#include "utils/frontmatter.hpp"
#include "utils/encoding.hpp"
#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace acecode {

namespace {

constexpr size_t FRONTMATTER_READ_BUDGET = 8 * 1024; // first 8KB is plenty

std::string read_frontmatter_chunk(const fs::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return "";
    std::string buf(FRONTMATTER_READ_BUDGET, '\0');
    ifs.read(buf.data(), static_cast<std::streamsize>(FRONTMATTER_READ_BUDGET));
    buf.resize(static_cast<size_t>(ifs.gcount()));
    // A SKILL.md larger than the read budget gets sliced at an arbitrary byte,
    // often mid-character. Drop the partial trailing UTF-8 sequence so ensure_utf8
    // doesn't see "invalid UTF-8" and re-decode the whole (valid UTF-8) chunk as
    // the system codepage — which would turn the frontmatter into mojibake.
    trim_trailing_partial_utf8(buf);
    return ensure_utf8(buf);
}

std::string truncate(const std::string& s, size_t n) {
    if (s.size() <= n) return s;
    // 字节预算截断必须回退到 UTF-8 序列边界,否则切在多字节字符中间会
    // 留下"残缺引导字节 + '.'"的非法序列(如 0xE9 0x94 + "..." 的 0x2E),
    // 进入 skills 索引后会被 body.dump() 以 type_error.316 打挂整个请求。
    return truncate_utf8_prefix(s, n, "...");
}

std::string first_non_empty_body_line(const std::string& body) {
    std::istringstream iss(body);
    std::string line;
    while (std::getline(iss, line)) {
        std::string t;
        t.reserve(line.size());
        size_t i = 0;
        while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
        while (i < line.size()) t.push_back(line[i++]);
        while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back()))) t.pop_back();
        if (t.empty()) continue;
        if (t.front() == '#') continue;
        return t;
    }
    return "";
}

std::string derive_category(const fs::path& skill_dir, const fs::path& scan_root) {
    // 扫描时 skill_dir 就是从 scan_root 往下枚举出来的,按字面取相对路径即可。
    // fs::relative 会先把两边各规范化一遍(各开一次文件句柄),技能多的时候光这一步
    // 就是上千次磁盘访问;只有字面上不在根下面时(调用方自己拼的路径)才退回它。
    fs::path rel = skill_dir.lexically_relative(scan_root);
    if (rel.empty() || *rel.begin() == "..") {
        std::error_code ec;
        rel = fs::relative(skill_dir, scan_root, ec);
        if (ec) return "";
    }
    if (rel == ".") return "";
    auto it = rel.begin();
    if (it == rel.end()) return "";
    // rel = "<category>/<name>" (at minimum two components) → first segment
    // is the category. A flat "<name>" layout has no category.
    auto first = *it;
    ++it;
    if (it == rel.end()) return "";
    return path_to_utf8(first);
}

} // namespace

std::string current_platform_identifier() {
#if defined(_WIN32)
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#elif defined(__linux__)
    return "linux";
#else
    return "unknown";
#endif
}

bool skill_matches_platform(const std::vector<std::string>& platforms) {
    if (platforms.empty()) return true;
    std::string current = current_platform_identifier();
    for (const auto& p : platforms) {
        std::string lower;
        lower.reserve(p.size());
        for (char c : p) lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        if (lower == current) return true;
    }
    return false;
}

std::string normalize_skill_command_key(const std::string& name) {
    std::string out;
    out.reserve(name.size());
    for (char c : name) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (uc == ' ' || uc == '_') {
            out.push_back('-');
        } else if (std::isalnum(uc)) {
            out.push_back(static_cast<char>(std::tolower(uc)));
        } else if (c == '-') {
            out.push_back('-');
        }
        // else: drop silently (matches hermes behaviour)
    }
    // Collapse multiple hyphens and trim.
    std::string collapsed;
    collapsed.reserve(out.size());
    bool last_hyphen = false;
    for (char c : out) {
        if (c == '-') {
            if (last_hyphen) continue;
            last_hyphen = true;
        } else {
            last_hyphen = false;
        }
        collapsed.push_back(c);
    }
    while (!collapsed.empty() && collapsed.front() == '-') collapsed.erase(collapsed.begin());
    while (!collapsed.empty() && collapsed.back() == '-')  collapsed.pop_back();
    return collapsed;
}

std::string plugin_skill_command_key(const std::string& plugin, const std::string& skill) {
    const std::string plugin_key = normalize_skill_command_key(plugin);
    const std::string skill_key = normalize_skill_command_key(skill);
    if (plugin_key.empty() || skill_key.empty()) return {};
    return plugin_key + ":" + skill_key;
}

std::string apply_skill_text_substitutions(const SkillMetadata& meta, std::string text) {
    if (meta.text_substitutions.empty() || text.find("${") == std::string::npos) return text;
    for (const auto& [from, to] : meta.text_substitutions) {
        std::size_t pos = 0;
        while ((pos = text.find(from, pos)) != std::string::npos) {
            text.replace(pos, from.size(), to);
            pos += to.size();
        }
    }
    return text;
}

std::optional<SkillMetadata> load_skill_from_dir(const fs::path& dir,
                                                 const fs::path& scan_root) {
    fs::path skill_md = dir / "SKILL.md";
    std::error_code ec;
    if (!fs::is_regular_file(skill_md, ec)) {
        return std::nullopt;
    }
    return parse_skill_file(skill_md, dir, scan_root);
}

std::optional<SkillMetadata> parse_skill_file(const fs::path& skill_md,
                                              const fs::path& dir,
                                              const fs::path& scan_root,
                                              bool* unreadable) {
    if (unreadable) *unreadable = false;
    std::string chunk = read_frontmatter_chunk(skill_md);
    if (chunk.empty()) {
        if (unreadable) *unreadable = true;
        LOG_WARN("[skills] Empty or unreadable SKILL.md: " + path_to_utf8(skill_md));
        return std::nullopt;
    }

    auto [fm, body] = parse_frontmatter(chunk);

    SkillMetadata meta;
    meta.skill_md_path = skill_md;
    meta.skill_dir = dir;
    meta.scan_root = scan_root;

    std::string fm_name = get_string(fm, "name");
    if (fm_name.empty()) {
        meta.name = path_to_utf8(dir.filename());
    } else {
        meta.name = fm_name;
    }

    meta.command_key = normalize_skill_command_key(meta.name);
    if (meta.command_key.empty()) {
        LOG_WARN("[skills] Skill name '" + meta.name + "' has no usable command slug; skipping " + path_to_utf8(skill_md));
        return std::nullopt;
    }

    std::string desc = get_string(fm, "description");
    if (desc.empty()) desc = first_non_empty_body_line(body);
    meta.description = ensure_utf8(truncate(desc, 1024));

    // 可选触发条件:写明"什么时候该用这个 skill"。主键 whenToUse 与
    // claude-code 的 frontmatter 约定一致,snake_case 作别名。
    std::string when = get_string(fm, "whenToUse");
    if (when.empty()) when = get_string(fm, "when_to_use");
    meta.when_to_use = ensure_utf8(truncate(when, 1024));

    meta.category = derive_category(dir, scan_root);
    meta.platforms = get_list(fm, "platforms");

    // tags live under metadata.hermes.tags (hermes convention) OR metadata.tags
    if (const FrontmatterValue* tv = get_nested(fm, {"metadata", "hermes", "tags"})) {
        if (tv->is_list()) meta.tags = tv->list_value;
    }
    if (meta.tags.empty()) {
        if (const FrontmatterValue* tv = get_nested(fm, {"metadata", "tags"})) {
            if (tv->is_list()) meta.tags = tv->list_value;
        }
    }

    return meta;
}

} // namespace acecode
