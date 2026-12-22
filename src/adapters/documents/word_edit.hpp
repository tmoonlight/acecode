#pragma once

// 按一串 JSON 指令修改 .docx;对话工具 docx_edit 和网页编辑共用(docs/documents.md)。
//
// 一批指令里的段落编号都指修改之前的文件。有一条不行就整批不做,调用方要丢弃 package。

#include "document_edit.hpp"
#include "word_model.hpp"

namespace acecode::documents {

DocumentEditResult apply_word_edits(Package& package, const nlohmann::json& edits, const DocumentEditOptions& options);

// 指令的参数说明(JSON Schema),与实现放在一起,免得两边对不上。
nlohmann::json word_edit_schema();

} // namespace acecode::documents
