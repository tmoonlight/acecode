#pragma once

// 把工作簿写成给模型看的文字(xlsx_read)。

#include "workbook.hpp"

#include <cstddef>
#include <optional>
#include <string>

namespace acecode::documents {

// 工作表清单、表格、名称,加上一张表里一片区域的内容。range 不给就是有内容的范围;
// 超过 max_bytes 就停下来并写明从哪里接着读。读不了时返回 nullopt,error 写原因。
std::optional<std::string> describe_workbook(const Workbook& workbook, int sheet, const std::optional<CellRange>& range,
                                             std::size_t max_bytes, std::string& error);
// 只有一片区域的内容,一行一条。
std::string describe_cells(const Workbook& workbook, int sheet, const CellRange& range, std::size_t max_bytes);

// 把零散的格子并成几片,写成 A1:B3, D5;超过 limit 片时后面写成还有几格。
std::string summarized_cells(const std::vector<CellAt>& cells, std::size_t limit);

} // namespace acecode::documents
