#pragma once

// 单元格格式表翻成预览能直接画的样子:字体、颜色、底色、边框、对齐、数字格式(docs/documents.md)。

#include "ooxml/package.hpp"

#include <nlohmann/json_fwd.hpp>
#include <string>

namespace acecode::documents {

// 一项对应一个格式编号,只写与默认不同的几样。读不了格式表时是空列表。
// workbook_part 是 xl/workbook.xml,格式表和主题由它的关系表找。
nlohmann::json cell_looks(const ooxml::Package& package, const std::string& workbook_part);

} // namespace acecode::documents
