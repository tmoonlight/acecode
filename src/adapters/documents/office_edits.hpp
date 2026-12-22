#pragma once

// Word 和 Excel 修改的唯一入口:对话工具与网页的修改接口都从这里走(docs/documents.md)。

#include "document_edit.hpp"

#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>

namespace acecode::documents {

enum class DocumentKind { None, Word, Sheet };
// 按扩展名:.docx 是 Word,.xlsx / .xlsm 是 Excel。extension 是小写的,带点。
DocumentKind document_kind(const std::string& extension);

// 在一份文件上执行一串指令,返回新的文件内容(还没有做存盘前检查)。
// 文件读不了时 error 写原因;指令不行时原因在 applied.error。两种情况都返回 nullopt。
std::optional<std::string> apply_document_edits(DocumentKind kind, const std::string& bytes, const nlohmann::json& edits,
                                                const DocumentEditOptions& options, DocumentEditResult& applied, std::string& error);

} // namespace acecode::documents
