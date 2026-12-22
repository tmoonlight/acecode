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

// 把一次修改退回去:那次修改把 before 变成了 after,文件现在是 current。
// 之后没人动过(current 就是 after)时整份换回 before;又被别处改过时只把那次动过的段落、单元格、批注换回去,
// 而且要求它们现在仍是那次改完的样子。对不上返回 nullopt,error 写原因。重做就是把 before 和 after 对调。
std::optional<std::string> revert_document_edits(DocumentKind kind, const std::string& before, const std::string& after,
                                                 const std::string& current, std::string& error);

} // namespace acecode::documents
