#include "utils/project_root.hpp"

#include "utils/cwd_hash.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <filesystem>
#include <system_error>

namespace acecode {

namespace fs = std::filesystem;

std::optional<std::string> resolve_project_root(const std::string& cwd) {
    if (cwd.empty()) return std::nullopt;
    std::error_code ec;
    const fs::path absolute = fs::absolute(path_from_utf8(cwd), ec);
    if (ec) return std::nullopt;
    fs::path start = fs::weakly_canonical(absolute, ec);
    if (ec) return std::nullopt;
#ifdef _WIN32
    start = path_from_utf8(normalize_cwd_for_hash(path_to_utf8(start)));
#endif
    for (const auto& directory : get_project_dirs_up_to_home(path_to_utf8(start))) {
        const auto current = path_from_utf8(directory);
        if (fs::exists(current / ".acecode" / "mcp.json", ec) || fs::exists(current / ".git", ec)) {
            return path_to_utf8(current);
        }
    }
    return path_to_utf8(start);
}

} // namespace acecode
