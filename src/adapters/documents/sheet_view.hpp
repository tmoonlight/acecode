#pragma once

// 表格预览要的内容(docs/documents.md)。数字按格式写成文字由页面做,这里给原值和格式代码。
//
// 一格写成 [行, 列, 格式编号, 种类, 值, 公式],行列从 1 数,后面用不着的省掉。种类:
//   n 数字  s 文字  b 真假  e 错误值  ? 公式还没有结果  空串 没有内容

#include "workbook.hpp"

#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>

namespace acecode::documents {

// 整本工作簿:{styles, date1904, sheets:[{name, cells, rows, columns, merges, row_height}]}。
// 图表工作表和读不了的工作表没有 cells。
nlohmann::json workbook_view(const ooxml::Package& package, const Workbook& workbook);

// 自己的一次修改(或撤销)动了哪些格子:{styles?, sheets:[{name, cells, rows?, columns?}]}。行高或列宽变了才有后两个,各是全部。
// 动得太多、说不清楚时返回 nullopt,页面重新读整份。
std::optional<nlohmann::json> workbook_changes(const std::string& before, const std::string& after);

} // namespace acecode::documents
