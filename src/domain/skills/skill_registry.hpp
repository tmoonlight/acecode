#pragma once

#include "skill_metadata.hpp"

#include <filesystem>
#include <mutex>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace acecode {

// Discovery for SKILL.md documents. Thread-safe for concurrent reads and
// reloads. Read APIs refresh from disk before returning so skill edits made
// while ACECode is running are visible without restart or manual reload.
//
// 「重新读磁盘」是走一遍扫描根的目录;没变过的 SKILL.md 不再打开(见
// skill_scan_cache.hpp)。一段代码里要连着读好几次时,外面套一个 SkillScanScope,
// 目录也只走一遍。
class SkillRegistry {
public:
    SkillRegistry() = default;

    // Freeze discovery policy while retaining the existing live disk reads.
    std::shared_ptr<const SkillRegistry> snapshot() const;

    // Set the scan roots before calling scan(). First entry is typically
    // ~/.acecode/skills/, later entries come from config.skills.external_dirs.
    void set_scan_roots(std::vector<std::filesystem::path> roots);

    // Set the disabled-name set. Skills with matching name are silently omitted
    // from scan results.
    void set_disabled(std::unordered_set<std::string> disabled);

    // Optional exact allowlist applied in addition to disabled names. nullopt
    // means unrestricted; an engaged empty set intentionally selects no skills.
    void set_allowed(std::optional<std::unordered_set<std::string>> allowed);

    // Atomically replace all discovery/policy inputs. Active session registries
    // use this when daemon-wide Skill policy changes so readers never observe a
    // mixture of old allowlist and new disabled state.
    void configure(
        std::vector<std::filesystem::path> roots,
        std::unordered_set<std::string> disabled,
        std::optional<std::unordered_set<std::string>> allowed);

    // Workspace used to decide which plugins are enabled (project / local plugin
    // settings). Empty = global plugin state only. configure() leaves it as is.
    void set_working_dir(std::string working_dir);

    // Recursively scan every root for SKILL.md, deduplicate by skill name
    // (first-seen wins, local roots first), drop platform-incompatible or
    // disabled skills, and populate the internal list.
    void scan();

    // Re-run scan(). Equivalent but named for /skills reload clarity.
    void reload() { scan(); }

    // Return an immutable copy of the current skill list, optionally filtered
    // by category.
    std::vector<SkillMetadata> list(const std::string& category = "") const;

    // Look up a skill by name or by command_key. Returns nullopt if missing.
    std::optional<SkillMetadata> find(const std::string& name_or_key) const;

    // Read the full SKILL.md body (post-frontmatter) for a skill.
    std::string read_skill_body(const std::string& name) const;

    // Read the complete SKILL.md, including frontmatter. Explicit Skill
    // selection uses this to build Codex-compatible `<skill>` instructions.
    // nullopt distinguishes an unreadable/missing file from a valid empty file.
    std::optional<std::string> read_skill_text(const std::string& name) const;

    // Return relative paths of supporting files under references/, templates/,
    // scripts/, assets/ (in that order). Empty when none exist.
    std::vector<std::string> list_supporting_files(const std::string& name) const;

    // Resolve an absolute path to a file inside the skill directory. Rejects
    // ".." traversal. Returns nullopt when the skill or file does not exist
    // or escapes the skill directory.
    std::optional<std::filesystem::path> resolve_skill_file(
        const std::string& name, const std::string& relative_path) const;

private:
    void refresh_from_disk() const;

    mutable std::mutex mu_;
    std::vector<std::filesystem::path> roots_;
    std::unordered_set<std::string> disabled_;
    std::optional<std::unordered_set<std::string>> allowed_;
    std::string working_dir_;
    mutable std::vector<SkillMetadata> skills_;
};

} // namespace acecode
