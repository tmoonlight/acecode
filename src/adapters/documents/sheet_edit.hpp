#pragma once

// 按一串 JSON 指令修改 .xlsx / .xlsm;对话工具 xlsx_edit 和网页编辑共用(docs/documents.md)。
// 有一条不行就整批不做,调用方要丢弃 package。

#include "document_edit.hpp"
#include "ooxml/package.hpp"

namespace acecode::documents {

DocumentEditResult apply_sheet_edits(ooxml::Package& package, const nlohmann::json& edits, const DocumentEditOptions& options);

// 指令的参数说明(JSON Schema)。
nlohmann::json sheet_edit_schema();

} // namespace acecode::documents
