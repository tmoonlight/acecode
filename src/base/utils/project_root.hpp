#pragma once

#include <optional>
#include <string>

namespace acecode {

// 项目根目录:从 cwd 向上(到用户目录为止,用户目录本身是 git 仓库也不越过)找第一个
// 含 .acecode/mcp.json 或 .git 的目录,找不到就是 cwd 本身。项目级 MCP 配置
// (.acecode/mcp.json)与插件的项目级启用(.acecode/settings*.json)共用这一个规则,
// 同一个工作区不会出现两个不同的根。路径先 weakly_canonical,Windows 上再按
// normalize_cwd_for_hash 规整(用户目录可能是 junction)。cwd 为空或无法解析时返回 nullopt。
std::optional<std::string> resolve_project_root(const std::string& cwd);

} // namespace acecode
