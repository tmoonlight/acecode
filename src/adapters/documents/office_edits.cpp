#include "office_edits.hpp"

#include "sheet_edit.hpp"
#include "word_edit.hpp"
#include "workbook.hpp"

namespace acecode::documents {

DocumentKind document_kind(const std::string& extension) {
    if (extension == ".docx") return DocumentKind::Word;
    return extension == ".xlsx" || extension == ".xlsm" ? DocumentKind::Sheet : DocumentKind::None;
}

std::optional<std::string> apply_document_edits(DocumentKind kind, const std::string& bytes, const nlohmann::json& edits,
                                                const DocumentEditOptions& options, DocumentEditResult& applied, std::string& error) {
    const auto package = kind == DocumentKind::Word ? open_word(bytes, &error) : open_workbook(bytes, &error);
    if (!package) return std::nullopt;
    applied = kind == DocumentKind::Word ? apply_word_edits(*package, edits, options) : apply_sheet_edits(*package, edits, options);
    return applied.ok ? package->save(&error) : std::nullopt;
}

} // namespace acecode::documents
