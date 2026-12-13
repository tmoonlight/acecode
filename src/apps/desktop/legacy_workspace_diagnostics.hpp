#pragma once

#include "utils/joining_thread.hpp"

#include <cstddef>
#include <string>

namespace acecode::desktop {

// 只读检查旧版 projects/<hash>/run 下的目录，返回实际看到的数量。
std::size_t log_legacy_workspace_run_dirs(const std::string& projects_dir, const StopToken& stop);

} // namespace acecode::desktop
