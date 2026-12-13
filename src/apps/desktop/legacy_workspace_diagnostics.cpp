#include "legacy_workspace_diagnostics.hpp"

#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <filesystem>
#include <system_error>

namespace acecode::desktop {

std::size_t log_legacy_workspace_run_dirs(const std::string& projects_dir, const StopToken& stop) {
    namespace fs = std::filesystem;
    if (stop.stop_requested()) return 0;
    std::size_t count = 0;
    std::error_code ec;
    for (fs::directory_iterator project(path_from_utf8(projects_dir), ec), end;
         !ec && project != end && !stop.stop_requested(); project.increment(ec)) {
        std::error_code item_ec;
        if (!project->is_directory(item_ec)) continue;
        const auto run_dir = project->path() / "run";
        if (!fs::is_directory(run_dir, item_ec)) continue;
        for (fs::directory_iterator run(run_dir, item_ec);
             !item_ec && run != end && !stop.stop_requested(); run.increment(item_ec)) {
            std::error_code entry_ec;
            if (!run->is_directory(entry_ec)) continue;
            ++count;
            if (count <= 8) {
                LOG_WARN("[desktop] legacy workspace run dir ignored by shared daemon: " +
                         path_to_utf8(run->path()));
            }
        }
    }
    if (count > 8) {
        LOG_WARN("[desktop] legacy workspace run dirs ignored by shared daemon: " +
                 std::to_string(count) + " total");
    }
    return count;
}

} // namespace acecode::desktop
