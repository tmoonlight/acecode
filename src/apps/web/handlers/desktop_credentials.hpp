#pragma once

#include <string>

namespace acecode::web {
std::string load_desktop_refresh();
bool save_desktop_refresh(const std::string& token);
} // namespace acecode::web
