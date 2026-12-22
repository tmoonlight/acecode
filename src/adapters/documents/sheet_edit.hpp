#pragma once

// 按一串 JSON 指令修改 .xlsx / .xlsm;对话工具 xlsx_edit 和网页编辑共用(docs/documents.md)。
// 有一条不行就整批不做,调用方要丢弃 package。

#include "document_edit.hpp"
#include "ooxml/package.hpp"

#include <string>
#include <vector>

namespace acecode::documents {

DocumentEditResult apply_sheet_edits(ooxml::Package& package, const nlohmann::json& edits, const DocumentEditOptions& options);

// 撤销:那次修改把 before 变成了 after,这里把动过的单元格和批注换回 before。
// 它们现在的样子与 after 对不上就抛 EditError。返回这里管的部件名。
std::vector<std::string> restore_sheet_edits(ooxml::Package& package, const ooxml::Package& before, const ooxml::Package& after);

// 指令的参数说明(JSON Schema)。
nlohmann::json sheet_edit_schema();

} // namespace acecode::documents
