#pragma once

// 对话里读 PPT、改 PPT 的两个工具:pptx_read / pptx_edit(docs/slides.md)。

#include "tool_executor.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace acecode {

ToolImpl create_pptx_read_tool();
ToolImpl create_pptx_edit_tool();

// "2,5-7" → 从 0 数的页码。空串是全部(返回空表);写错或超出 count 返回 nullopt。
std::optional<std::vector<std::size_t>> parse_slide_range(const std::string& text, std::size_t count);

} // namespace acecode
