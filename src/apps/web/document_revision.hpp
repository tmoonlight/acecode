#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace acecode::web {

// 文件内容的版本号(SHA-256)。页面每两秒问一次「文件变没变」,大小和修改时间没变就不重算。
// 正被整份替换时稍等再试,仍读不了返回 nullopt。
std::optional<std::string> document_revision(const std::filesystem::path& path);

} // namespace acecode::web
