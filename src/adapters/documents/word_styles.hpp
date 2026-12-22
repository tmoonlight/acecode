#pragma once

// Word 只把用过的样式写进文件,新文档里常常没有「标题 2」。要用的内置样式不在时照 Word 的默认样子补一份。

#include "word_model.hpp"

#include <string>

namespace acecode::documents {

// 返回样式编号;不认识这个名字时返回空串。
std::string ensure_style(Package& package, WordDocument& document, const std::string& name);

} // namespace acecode::documents
