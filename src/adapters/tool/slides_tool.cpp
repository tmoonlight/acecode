#include "slides_tool.hpp"

#include "document_path.hpp"
#include "llm/tool_icons.hpp"
#include "mtime_tracker.hpp"
#include "slides/deck_edit.hpp"
#include "slides/deck_model.hpp"
#include "slides/deck_template.hpp"
#include "slides/pptx_check.hpp"
#include "slides_document.hpp"
#include "tool_args_parser.hpp"
#include "tool_errors.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>

namespace acecode {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMaxDescriptionBytes = 48 * 1024;
constexpr std::uintmax_t kMaxPictureBytes = 50ull * 1024 * 1024;

using ResolvedPath = ResolvedDocumentPath;

ResolvedPath resolve_deck(const ToolArgsParser& parser, const ToolContext& ctx) {
    const auto given = parser.get_or<std::string>("file_path", "");
    if (given.empty()) return {{}, ToolErrors::missing_parameter("file_path")};
    auto out = resolve_document_file(given, ctx);
    if (!out.error.empty()) return out;
    if (!is_slides_path(out.path)) return {{}, "[Error] Only .pptx files are supported: " + out.path};
    std::error_code ec;
    if (fs::file_size(path_from_utf8(out.path), ec) > kMaxSlidesBytes) return {{}, "[Error] The file is larger than 200 MB."};
    return out;
}

std::string unreadable(const std::string& path, const std::string& reason) {
    if (reason == "encrypted or legacy file") {
        return "[Error] " + path + " is password protected or in the old .ppt format.";
    }
    return "[Error] " + path + " cannot be read as a presentation: " + reason;
}

std::optional<std::string> read_picture(const std::string& given, const ToolContext& ctx, std::string& error) {
    const auto resolved = resolve_document_file(given, ctx);
    if (!resolved.error.empty()) {
        error = "picture not found: " + given;
        return std::nullopt;
    }
    const auto path = path_from_utf8(resolved.path);
    std::error_code ec;
    if (fs::file_size(path, ec) > kMaxPictureBytes || ec) {
        error = "the picture is larger than 50 MB";
        return std::nullopt;
    }
    std::ifstream in(path, std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.empty()) {
        error = "the picture cannot be read: " + given;
        return std::nullopt;
    }
    return bytes;
}

ToolSummary summary_of(const char* verb, const std::string& path, const char* unit, std::size_t count, const char* icon) {
    ToolSummary summary;
    summary.verb = verb;
    summary.object = path;
    summary.metrics.emplace_back(unit, std::to_string(count));
    summary.icon = tool_icon(icon);
    return summary;
}

ToolResult execute_read(const std::string& arguments, const ToolContext& ctx) {
    ToolArgsParser parser(arguments);
    if (parser.has_error()) return ToolResult{parser.error(), false};
    const auto target = resolve_deck(parser, ctx);
    if (!target.error.empty()) return ToolResult{target.error, false};
    auto bytes = read_document_file(target.path);
    if (!bytes) return ToolResult{ToolErrors::cannot_open_file(target.path), false};
    const auto revision = sha256_hex(*bytes);
    std::string problem;
    const auto package = slides::PptxPackage::open(std::move(*bytes), &problem);
    if (!package) return ToolResult{unreadable(target.path, problem), false};
    const auto count = package->slides().size();
    const auto pages = parse_slide_range(parser.get_or<std::string>("slides", ""), count);
    if (!pages) {
        return ToolResult{ToolErrors::invalid_parameter("slides",
            "use numbers from 1 to " + std::to_string(count) + " such as \"2,5-7\""), false};
    }
    ToolResult result{document_revision_line(revision) + slides::describe_deck(*package, *pages, kMaxDescriptionBytes), true};
    result.summary = summary_of("Read", target.path, "slides", pages->empty() ? count : pages->size(), "file_read");
    MtimeTracker::instance().record_document_revision(target.path, ctx.session_id, revision);
    return result;
}

std::string report(const slides::DeckEditResult& applied) {
    std::string text;
    for (const auto& line : applied.done) text += "- " + line + "\n";
    for (const auto& line : applied.warnings) text += "Warning: " + line + "\n";
    for (const auto& page : applied.added) text += "\n" + page;
    return text;
}

// 先在内存里做好整份再落盘:中途有一条不行,就不会留下半成品。
ToolResult create_deck(const ToolArgsParser& parser, const nlohmann::json& edits, const slides::DeckEditOptions& options,
                       const ToolContext& ctx) {
    const auto* theme = slides::find_deck_theme(parser.get_or<std::string>("create", ""));
    if (!theme) return ToolResult{ToolErrors::invalid_parameter("create", "use one of the listed themes"), false};
    const auto given = parser.get_or<std::string>("file_path", "");
    if (given.empty()) return ToolResult{ToolErrors::missing_parameter("file_path"), false};
    const auto target = resolve_document_path(given, ctx);
    if (!target.error.empty()) return ToolResult{target.error, false};
    if (!is_slides_path(target.path)) return ToolResult{"[Error] The file name must end in .pptx: " + target.path, false};
    auto bytes = slides::new_deck(*theme);
    slides::DeckEditResult applied;
    if (edits.is_array() && !edits.empty()) {
        std::string error;
        const auto package = slides::PptxPackage::open(bytes, &error);
        if (package) applied = slides::apply_deck_edits(*package, edits, options);
        if (!applied.ok) return ToolResult{"[Error] " + (applied.error.empty() ? error : applied.error) + ". Nothing was created.", false};
        const auto saved = package->save(&error);
        auto prepared = slides::prepare_for_save(saved.value_or(std::string{}), bytes);
        if (prepared.bytes.empty()) return ToolResult{"[Error] The presentation could not be written: " + prepared.error, false};
        bytes = std::move(prepared.bytes);
    }
    const auto created = create_document_file(target.path, bytes, [&ctx, &target] { save_document_checkpoint(ctx, target.path); });
    if (created.status == SlidesUpdate::Status::Conflict) {
        return ToolResult{"[Error] " + target.path + " already exists. Use pptx_read before editing it, or choose another name.", false};
    }
    if (!created.written) return ToolResult{ToolErrors::cannot_write_file(target.path), false};
    MtimeTracker::instance().record_document_revision(target.path, ctx.session_id, created.revision);
    ToolResult result{"Created " + target.path + "\n" + document_revision_line(created.revision) + report(applied), true};
    const auto package = slides::PptxPackage::open(bytes);
    result.summary = summary_of("Created", target.path, "slides", package ? package->slides().size() : 1, "file_write");
    mark_workspace_scratch_change(result, ctx);
    return result;
}

ToolResult revision_conflict() {
    return ToolResult{"[Error] The presentation has changed or the revision is stale. Nothing was changed. "
                      "Use pptx_read again. Check the new slide numbers and shape ids, preserve the user's changes "
                      "and plan new edits. Do not replay stale edits. If they conflict with the user's changes, ask first.", false};
}

ToolResult execute_edit(const std::string& arguments, const ToolContext& ctx) {
    ToolArgsParser parser(arguments);
    if (parser.has_error()) return ToolResult{parser.error(), false};
    const auto input = nlohmann::json::parse(arguments, nullptr, false);
    const auto edits = input.is_object() && input.contains("edits") ? input["edits"] : nlohmann::json{};
    slides::DeckEditOptions options;
    options.read_image = [&ctx](const std::string& path, std::string& error) { return read_picture(path, ctx, error); };
    if (!parser.get_or<std::string>("create", "").empty()) return create_deck(parser, edits, options, ctx);
    const auto target = resolve_deck(parser, ctx);
    if (!target.error.empty()) return ToolResult{target.error, false};
    const auto revision = parser.get_or<std::string>("revision", "");
    const auto baseline = MtimeTracker::instance().document_revision(target.path, ctx.session_id);
    if (!baseline || revision.empty()) {
        return ToolResult{"[Error] Editing an existing presentation requires a revision from pptx_read in this session "
                          "or the last successful pptx_edit. Read the file with pptx_read first. Nothing was changed.", false};
    }
    // 对话只抄短版本号，锁内始终比较实际读到的整份文件摘要。
    if (revision != baseline->substr(0, kDocumentRevisionLength) && revision != *baseline) return revision_conflict();
    slides::DeckEditResult applied;
    SlidesUpdateRequest request;
    request.path = target.path;
    request.expected_revision = *baseline;
    request.change = [&applied, &edits, &options](const std::string& current, std::string& error) -> std::optional<std::string> {
        const auto package = slides::PptxPackage::open(current, &error);
        if (!package) return std::nullopt;
        applied = slides::apply_deck_edits(*package, edits, options);
        if (!applied.ok) {
            error = applied.error;
            return std::nullopt;
        }
        return package->save(&error);
    };
    request.before_write = [&ctx, &target] { save_document_checkpoint(ctx, target.path); };
    const auto update = update_slides_file(request);
    using Status = SlidesUpdate::Status;
    if (update.status != Status::Saved) {
        if (update.status == Status::Conflict) return revision_conflict();
        std::string message;
        if (update.status == Status::Declined && !applied.error.empty()) message = applied.error + ". Nothing was changed.";
        else if (update.status == Status::Declined) return ToolResult{unreadable(target.path, update.detail), false};
        else if (update.status == Status::Rejected) {
            message = "PowerPoint could not open the result (" + update.detail + "). Nothing was changed.";
        } else if (update.status == Status::Busy) {
            message = "The file is in use, probably open in PowerPoint. Nothing was changed. Ask the user to close it there.";
        } else {
            return ToolResult{ToolErrors::cannot_open_file(target.path), false};
        }
        return ToolResult{"[Error] " + message, false};
    }
    const std::string head = update.written ? "Saved " + target.path + "\n" : "The file already looked like this; nothing was written.\n";
    MtimeTracker::instance().record_document_revision(target.path, ctx.session_id, update.revision);
    ToolResult result{head + document_revision_line(update.revision) + report(applied), true};
    result.summary = summary_of("Edited", target.path, "edits", applied.done.size(), "file_edit");
    mark_workspace_scratch_change(result, ctx);
    return result;
}

nlohmann::json file_path_property() {
    return {{"type", "string"}, {"description", "Path of the .pptx file."}};
}

} // namespace

std::optional<std::vector<std::size_t>> parse_slide_range(const std::string& text, std::size_t count) {
    std::vector<std::size_t> out;
    std::size_t at = 0;
    const auto skip = [&text, &at] { while (at < text.size() && text[at] == ' ') ++at; };
    const auto number = [&text, &at, count]() -> std::optional<std::size_t> {
        std::size_t value = 0;
        const auto start = at;
        while (at < text.size() && text[at] >= '0' && text[at] <= '9' && value <= count) {
            value = value * 10 + static_cast<std::size_t>(text[at++] - '0');
        }
        if (at == start || value < 1 || value > count) return std::nullopt;
        return value;
    };
    skip();
    if (at == text.size()) return out;
    while (true) {
        skip();
        const auto first = number();
        if (!first) return std::nullopt;
        auto last = first;
        skip();
        if (at < text.size() && text[at] == '-') {
            ++at;
            skip();
            last = number();
            if (!last || *last < *first) return std::nullopt;
            skip();
        }
        for (auto page = *first; page <= *last; ++page) out.push_back(page - 1);
        if (at == text.size()) return out;
        if (text[at++] != ',') return std::nullopt;
    }
}

ToolImpl create_pptx_read_tool() {
    ToolImpl tool;
    tool.definition.name = "pptx_read";
    tool.definition.description =
        "Read a PowerPoint .pptx file: its revision and for each slide its shapes with id, kind, position in pixels and text, tables, "
        "chart data, SmartArt text and speaker notes. It shows the structure, not a picture of the slide.";
    tool.definition.parameters = {
        {"type", "object"},
        {"properties", {
            {"file_path", file_path_property()},
            {"slides", {{"type", "string"}, {"description", "Slides to read, such as \"3\" or \"2,5-7\". All by default."}}}}},
        {"required", nlohmann::json::array({"file_path"})}};
    tool.is_read_only = true;
    tool.execute = execute_read;
    return tool;
}

ToolImpl create_pptx_edit_tool() {
    auto themes = nlohmann::json::array();
    for (const auto& theme : slides::deck_themes()) themes.push_back(theme.id);
    ToolImpl tool;
    tool.definition.name = "pptx_edit";
    tool.definition.description =
        "Change a PowerPoint .pptx file in place, or make a new one with create. Everything that is not edited stays exactly as "
        "it was, including animations, charts and masters, so prefer this over a script. Read existing slides with pptx_read for "
        "the revision and shape ids. On conflict reread and preserve user changes. Each success returns the next revision. "
        "Edits run in order and slide numbers mean the deck as it is at that step; if one edit fails, nothing is "
        "saved. A new deck is 1280 x 720 px with one title slide (title is shape 2, subtitle shape 3) and the layouts 标题幻灯片, "
        "标题和内容, 节标题, 两栏内容, 比较, 三个重点, 图片和文字, 引用, 仅标题, 空白; vary them, keep text short, and use tables "
        "and charts on 仅标题.";
    tool.definition.parameters = {
        {"type", "object"},
        {"properties", {{"file_path", file_path_property()},
                        {"revision", {{"type", "string"}, {"description", "Required unless creating. Use the revision from pptx_read or the last successful pptx_edit."}}},
                        {"create", {{"type", "string"}, {"enum", themes}, {"description", "Make a new file with this look. It must not exist yet."}}},
                        {"edits", slides::deck_edit_schema()}}},
        {"required", nlohmann::json::array({"file_path", "edits"})}};
    tool.execute = execute_edit;
    return tool;
}

} // namespace acecode
