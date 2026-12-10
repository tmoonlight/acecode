#pragma once

#include <string>

namespace acecode::slides {

// 先写旁边的临时文件再整份换上去,换到一半断电也不会留下半个 PPT。
// 换不上(多半是 PowerPoint 正开着这个文件)返回 false,原文件不动、临时文件清掉。
bool replace_slides_file(const std::string& path, const std::string& bytes);

} // namespace acecode::slides
