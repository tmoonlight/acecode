#include "documents_tool.hpp"

#include "document_path.hpp"
#include "documents/document_check.hpp"
#include "documents/office_edits.hpp"
#include "documents/sheet_comments.hpp"
#include "documents/sheet_edit.hpp"
#include "documents/sheet_read.hpp"
#include "documents/word_comments.hpp"
#include "documents/word_edit.hpp"
#include "documents/word_read.hpp"
#include "llm/tool_icons.hpp"
#include "office_document.hpp"
#include "slides_document.hpp"
#include "tool_args_parser.hpp"
#include "tool_errors.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <nlohmann/json.hpp>

namespace acecode {
namespace {

using documents::DocumentKind;

constexpr std::size_t kMaxReadBytes = 48 * 1024;
constexpr std::size_t kMaxCommentBytes = 24 * 1024;
constexpr std::size_t kRevisionLength = 12;

struct Format {
    DocumentKind kind;
    const char* app;       // 报错时说的程序名
    const char* accepts;
    const char* file_path; // 参数说明
};
const Format kWord{DocumentKind::Word, "Word", ".docx files", "Path of the .docx file."};
const Format kSheet{DocumentKind::Sheet, "Excel", ".xlsx and .xlsm files", "Path of the .xlsx or .xlsm file."};

ResolvedDocumentPath resolve_target(const Format& format, const ToolArgsParser& parser, const ToolContext& ctx) {
    const auto given = parser.get_or<std::string>("file_path", "");
    if (given.empty()) return {{}, ToolErrors::missing_parameter("file_path")};
    auto out = resolve_document_file(given, ctx);
    if (!out.error.empty()) return out;
    if (documents::document_kind(lowercase_extension(out.path)) != format.kind) {
        return {{}, std::string("[Error] Only ") + format.accepts + " are supported: " + out.path};
    }
    std::error_code ec;
    if (std::filesystem::file_size(path_from_utf8(out.path), ec) > kMaxOfficeBytes) return {{}, "[Error] The file is larger than 200 MB."};
    return out;
}

std::string unreadable(const Format& format, const std::string& path, const std::string& reason) {
    if (reason == "encrypted or legacy file") {
        return "[Error] " + path + " is password protected or in an old " + format.app + " format.";
    }
    return "[Error] " + path + " cannot be read: " + reason;
}

ToolSummary summary_of(const char* verb, const std::string& path, const char* unit, std::size_t count, const char* icon) {
    ToolSummary summary;
    summary.verb = verb;
    summary.object = path;
    summary.metrics.emplace_back(unit, std::to_string(count));
    summary.icon = tool_icon(icon);
    return summary;
}

std::string revision_line(const std::string& sha256) { return "revision: " + sha256.substr(0, kRevisionLength) + "\n"; }

// "5" 或 "5-20"。空串是全部。
std::optional<std::pair<std::size_t, std::size_t>> parse_paragraphs(const std::string& text, std::size_t count) {
    if (text.empty()) return std::pair<std::size_t, std::size_t>{1, count};
    if (text.find_first_not_of("0123456789- ") != std::string::npos) return std::nullopt;
    const auto dash = text.find('-');
    const auto first = static_cast<std::size_t>(std::strtoull(text.c_str(), nullptr, 10));
    auto last = dash == std::string::npos ? first : static_cast<std::size_t>(std::strtoull(text.c_str() + dash + 1, nullptr, 10));
    if (dash != std::string::npos && last == 0) last = count; // "20-" 读到最后
    if (first < 1 || first > count || last < first) return std::nullopt;
    return std::pair{first, std::min(last, count)};
}

ToolResult read_word(const std::string& arguments, const ToolContext& ctx) {
    ToolArgsParser parser(arguments);
    if (parser.has_error()) return ToolResult{parser.error(), false};
    const auto target = resolve_target(kWord, parser, ctx);
    if (!target.error.empty()) return ToolResult{target.error, false};
    auto bytes = read_document_file(target.path);
    if (!bytes) return ToolResult{ToolErrors::cannot_open_file(target.path), false};
    const auto revision = sha256_hex(*bytes);
    std::string problem;
    const auto package = documents::open_word(std::move(*bytes), &problem);
    const auto document = package ? documents::load_word(*package, &problem) : std::nullopt;
    if (!document) return ToolResult{unreadable(kWord, target.path, problem), false};
    const auto count = document->paragraphs.size();
    const auto range = parse_paragraphs(parser.get_or<std::string>("paragraphs", ""), count);
    if (!range) {
        return ToolResult{ToolErrors::invalid_parameter("paragraphs", "use numbers from 1 to " + std::to_string(count) + " such as \"5\" or \"5-20\""), false};
    }
    auto comments = documents::word_comments(*package, *document);
    if (range->first > 1 || range->second < count) {
        comments.erase(std::remove_if(comments.begin(), comments.end(), [&range](const documents::DocumentComment& comment) {
            return comment.last < range->first || comment.first > range->second;
        }), comments.end());
    }
    ToolResult result{revision_line(revision) + std::to_string(count) + (count == 1 ? " paragraph\n\n" : " paragraphs\n\n") +
                          documents::describe_word(*package, *document, range->first, range->second, kMaxReadBytes) +
                          documents::describe_comments(comments, kMaxCommentBytes), true};
    result.summary = summary_of("Read", target.path, "paragraphs", range->second - range->first + 1, "file_read");
    return result;
}

ToolResult read_sheet(const std::string& arguments, const ToolContext& ctx) {
    ToolArgsParser parser(arguments);
    if (parser.has_error()) return ToolResult{parser.error(), false};
    const auto target = resolve_target(kSheet, parser, ctx);
    if (!target.error.empty()) return ToolResult{target.error, false};
    auto bytes = read_document_file(target.path);
    if (!bytes) return ToolResult{ToolErrors::cannot_open_file(target.path), false};
    const auto revision = sha256_hex(*bytes);
    std::string problem;
    const auto package = documents::open_workbook(std::move(*bytes), &problem);
    const auto workbook = package ? documents::Workbook::load(*package, &problem) : nullptr;
    if (!workbook) return ToolResult{unreadable(kSheet, target.path, problem), false};
    const auto name = parser.get_or<std::string>("sheet", "");
    int sheet = 0;
    if (!name.empty()) sheet = workbook->find_sheet(name);
    else while (sheet + 1 < static_cast<int>(workbook->sheets().size()) && !workbook->sheets()[static_cast<std::size_t>(sheet)].worksheet) ++sheet;
    if (sheet < 0) {
        std::string known;
        for (const auto& item : workbook->sheets()) known += (known.empty() ? "" : ", ") + item.name;
        return ToolResult{ToolErrors::invalid_parameter("sheet", "the workbook has " + known), false};
    }
    std::optional<documents::CellRange> range;
    if (const auto text = parser.get_or<std::string>("range", ""); !text.empty()) {
        range = documents::parse_range(text);
        if (!range) return ToolResult{ToolErrors::invalid_parameter("range", "use an address such as \"B2\" or \"A1:D20\""), false};
    }
    const auto text = documents::describe_workbook(*workbook, sheet, range, kMaxReadBytes, problem);
    if (!text) return ToolResult{unreadable(kSheet, target.path, problem), false};
    ToolResult result{revision_line(revision) + *text + documents::describe_sheet_comments(*package, *workbook, sheet, range, kMaxCommentBytes), true};
    result.summary = summary_of("Read", target.path, "sheets", workbook->sheets().size(), "file_read");
    return result;
}

std::string report(const documents::DocumentEditResult& applied) {
    std::string text;
    for (const auto& line : applied.done) text += "- " + line + "\n";
    for (const auto& line : applied.warnings) text += "Note: " + line + "\n";
    if (!applied.after.empty()) text += "\nNow:\n" + applied.after;
    return text;
}

ToolResult edit_document(const Format& format, const std::string& arguments, const ToolContext& ctx) {
    ToolArgsParser parser(arguments);
    if (parser.has_error()) return ToolResult{parser.error(), false};
    const auto target = resolve_target(format, parser, ctx);
    if (!target.error.empty()) return ToolResult{target.error, false};
    const auto revision = parser.get_or<std::string>("revision", "");
    if (revision.empty()) return ToolResult{ToolErrors::missing_parameter("revision"), false};
    const auto input = nlohmann::json::parse(arguments, nullptr, false);
    const auto edits = input.is_object() && input.contains("edits") ? input["edits"] : nlohmann::json{};

    documents::DocumentEditResult applied;
    DocumentUpdateRequest request;
    request.path = target.path;
    request.expected_revision = revision;
    request.change = [&format, &applied, &edits](const std::string& current, std::string& error) {
        return documents::apply_document_edits(format.kind, current, edits, {}, applied, error);
    };
    request.prepare = [](std::string next, const std::string& current) {
        auto checked = documents::check_for_save(std::move(next), current);
        return PreparedDocument{std::move(checked.bytes), std::move(checked.problems), std::move(checked.error)};
    };
    request.before_write = [&ctx, &target] { save_document_checkpoint(ctx, target.path); };
    const auto update = update_document_file(request);
    using Status = DocumentUpdate::Status;
    switch (update.status) {
    case Status::Saved: break;
    case Status::Conflict:
        return ToolResult{"[Error] The file has changed since revision " + revision + ". Nothing was changed. Read it again before editing.", false};
    case Status::Declined:
        if (applied.error.empty()) return ToolResult{unreadable(format, target.path, update.detail), false};
        return ToolResult{"[Error] " + applied.error + ". Nothing was changed.", false};
    case Status::Rejected:
        return ToolResult{std::string("[Error] ") + format.app + " could not open the result (" + update.detail + "). Nothing was changed.", false};
    case Status::Busy:
        return ToolResult{std::string("[Error] The file is in use, probably open in ") + format.app + ". Nothing was changed. Ask the user to close it there.", false};
    case Status::IoError:
        return ToolResult{ToolErrors::cannot_open_file(target.path), false};
    }
    const std::string head = update.written ? "Saved " + target.path + "\n" : "The file already looked like this; nothing was written.\n";
    ToolResult result{head + revision_line(update.revision) + report(applied), true};
    result.summary = summary_of("Edited", target.path, "edits", applied.done.size(), "file_edit");
    if (update.written) mark_workspace_scratch_change(result, ctx);
    return result;
}

nlohmann::json text_property(const char* description) { return {{"type", "string"}, {"description", description}}; }

ToolImpl make_tool(const char* name, const char* description, nlohmann::json properties, std::vector<std::string> required) {
    ToolImpl tool;
    tool.definition.name = name;
    tool.definition.description = description;
    tool.definition.parameters = {{"type", "object"}, {"properties", std::move(properties)}, {"required", std::move(required)}};
    return tool;
}

} // namespace

std::string office_reader_name(const std::string& path) {
    if (is_slides_path(path)) return "pptx_read";
    switch (documents::document_kind(lowercase_extension(path))) {
    case DocumentKind::Word: return "docx_read";
    case DocumentKind::Sheet: return "xlsx_read";
    case DocumentKind::None: break;
    }
    return {};
}

ToolImpl create_docx_read_tool() {
    auto tool = make_tool("docx_read",
        "Read a Word .docx file: its revision, every body paragraph with number, style and text, and the comments stored in it. Paragraphs in "
        "tables also show row and column.",
        {{"file_path", text_property(kWord.file_path)}, {"paragraphs", text_property("Only these, such as \"5\" or \"5-20\".")}}, {"file_path"});
    tool.is_read_only = true;
    tool.execute = read_word;
    return tool;
}

ToolImpl create_docx_edit_tool() {
    auto tool = make_tool("docx_edit",
        "Change a Word .docx file in place. Everything that is not edited stays exactly as it was, so prefer this over a script. "
        "Paragraph numbers mean the file as docx_read showed it, for all edits of one call. If one edit fails, nothing is saved. The result "
        "gives the new revision and numbers.",
        {{"file_path", text_property(kWord.file_path)}, {"revision", text_property("From docx_read or the last docx_edit.")},
         {"edits", documents::word_edit_schema()}}, {"file_path", "revision", "edits"});
    tool.execute = [](const std::string& arguments, const ToolContext& ctx) { return edit_document(kWord, arguments, ctx); };
    return tool;
}

ToolImpl create_xlsx_read_tool() {
    auto tool = make_tool("xlsx_read",
        "Read an Excel .xlsx or .xlsm file: its revision, sheets, tables and names, and the cells of one sheet with values, formulas, "
        "number formats and comments.",
        {{"file_path", text_property(kSheet.file_path)}, {"sheet", text_property("Sheet name. The first one by default.")},
         {"range", text_property("Such as \"A1:D20\". Everything by default.")}}, {"file_path"});
    tool.is_read_only = true;
    tool.execute = read_sheet;
    return tool;
}

ToolImpl create_xlsx_edit_tool() {
    auto tool = make_tool("xlsx_edit",
        "Change cells and comments of an Excel .xlsx or .xlsm file in place. Everything that is not edited stays exactly as it was, including charts, pivot "
        "tables and macros, so prefer this over a script. If one edit fails, nothing is saved. Formulas that depend on a change are "
        "recalculated; the few that cannot be are named in the result and stay without a value until the file is opened in Excel.",
        {{"file_path", text_property(kSheet.file_path)}, {"revision", text_property("From xlsx_read or the last xlsx_edit.")},
         {"edits", documents::sheet_edit_schema()}}, {"file_path", "revision", "edits"});
    tool.execute = [](const std::string& arguments, const ToolContext& ctx) { return edit_document(kSheet, arguments, ctx); };
    return tool;
}

} // namespace acecode
