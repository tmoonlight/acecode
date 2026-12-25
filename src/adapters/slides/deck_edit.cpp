#include "deck_edit.hpp"

#include "deck_fit.hpp"
#include "deck_pages.hpp"
#include "deck_template.hpp"
#include "edit_common.hpp"

#include <algorithm>
#include <set>

namespace acecode::slides {
namespace {

using namespace edit;

Done page_edit(PptxPackage& package, const std::string& action, const json& edit, DeckEditResult& result) {
    const auto index = slide_param(edit, package);
    const auto name = "slide " + std::to_string(index + 1);
    const auto following = std::to_string(index + 2);
    std::string error;
    if (action == "set_notes") {
        if (!set_notes(package, index, text_param(edit, "text"), error)) fail(error);
        return name + ": notes set";
    }
    if (action == "set_hidden") {
        const bool hidden = flag_param(edit, "hidden").value_or(true);
        if (!set_hidden(package, index, hidden, error)) fail(error);
        return name + (hidden ? ": hidden in the slide show" : ": shown in the slide show");
    }
    if (action == "delete_slide") {
        if (!delete_slide(package, index, error)) fail(error);
        return name + ": deleted";
    }
    if (action == "move_slide") {
        const auto to = slide_param(edit, package, "to");
        if (!move_slide(package, index, to, error)) fail(error);
        return name + ": moved to position " + std::to_string(to + 1);
    }
    if (action == "duplicate_slide") {
        if (!duplicate_slide(package, index, error)) fail(error);
        result.added_parts.push_back(package.slides()[index + 1]);
        return name + ": copied to slide " + following;
    }
    require_transitional(package);
    if (!add_slide(package, index, optional_text(edit, "layout"), texts_param(edit, "texts"), error)) fail(error);
    result.added_parts.push_back(package.slides()[index + 1]);
    const auto slide = open_slide(package, index + 1);
    for (const auto& shape : slide.shapes) result.texts.emplace_back(slide.part, shape.id);
    return "added slide " + following;
}

Done run(PptxPackage& package, const json& edit, const DeckEditOptions& options, DeckEditResult& result) {
    if (!edit.is_object()) fail("each edit must be an object");
    const auto action = text_param(edit, "action");
    if (action == "set_text") return set_text(package, edit, result);
    if (action == "replace_text") return replace_text(package, edit);
    if (action == "format") return format(package, edit, result);
    if (action == "set_position") return set_position(package, edit);
    if (action == "add_shape") return add_shape(package, edit, result);
    if (action == "delete_shape") return delete_shape(package, edit);
    if (action == "copy_shape") return copy_shapes(package, edit, options, result);
    if (action == "group") return group_shapes(package, edit, result);
    if (action == "ungroup") return ungroup_shape(package, edit, result);
    if (action == "add_picture") return add_picture(package, edit, options, result);
    if (action == "crop_picture") return crop_picture(package, edit);
    if (action == "add_table") return add_table(package, edit, result);
    if (action == "add_table_row" || action == "delete_table_row" || action == "add_table_column" || action == "delete_table_column") {
        return change_table(package, action, edit);
    }
    if (action == "add_chart") return add_chart(package, edit, result);
    if (action == "set_chart_data") return set_chart_data(package, edit);
    if (action == "set_theme") return set_theme(package, edit);
    if (action == "set_background") return set_background(package, edit);
    if (action == "set_layout") return set_layout(package, edit);
    if (action == "set_notes" || action == "add_slide" || action == "duplicate_slide" || action == "delete_slide" ||
        action == "move_slide" || action == "set_hidden") { // set_hidden 只有编辑器在用,没写进给模型的说明
        return page_edit(package, action, edit, result);
    }
    fail("unknown action \"" + action + "\"");
}

void collect_warnings(const PptxPackage& package, DeckEditResult& result) {
    const auto parts = package.slides();
    std::set<std::pair<std::string, int>> seen;
    for (const auto& item : result.texts) {
        const auto page = std::find(parts.begin(), parts.end(), item.first);
        if (page == parts.end() || !seen.insert(item).second) continue;
        const auto slide = load_slide(package, item.first);
        const auto* shape = slide ? slide->find(item.second) : nullptr;
        const auto warning = shape ? overflow_warning(package, *slide, *shape) : std::string{};
        if (!warning.empty()) result.warnings.push_back("slide " + std::to_string(page - parts.begin() + 1) + " " + warning);
    }
}

} // namespace

DeckEditResult apply_deck_edits(PptxPackage& package, const json& edits, const DeckEditOptions& options) {
    DeckEditResult result;
    if (!edits.is_array() || edits.empty()) {
        result.error = "edits must be a non-empty list";
        return result;
    }
    for (std::size_t i = 0; i < edits.size(); ++i) {
        try {
            result.done.push_back(run(package, edits[i], options, result));
        } catch (const EditError& problem) {
            result.error = "edit " + std::to_string(i + 1) + ": " + problem.message;
            return result;
        }
    }
    collect_warnings(package, result);
    // 加出来的页按最终的页码和内容报告:后面的指令可能删掉前面的页,也可能往新页上加东西。
    const auto parts = package.slides();
    std::set<std::string> reported;
    for (const auto& part : result.added_parts) {
        const auto page = std::find(parts.begin(), parts.end(), part);
        if (page == parts.end() || !reported.insert(part).second) continue;
        result.added.push_back(describe_slide(package, static_cast<std::size_t>(page - parts.begin())));
    }
    result.ok = true;
    return result;
}

json deck_edit_schema() {
    const auto field = [](const char* type, const char* description) {
        return json{{"type", type}, {"description", description}};
    };
    const auto plain = [](const char* type) { return json{{"type", type}}; };
    const auto choice = [](std::vector<std::string> values, const char* description) {
        json out{{"type", "string"}, {"enum", std::move(values)}};
        if (*description) out["description"] = description;
        return out;
    };
    const auto list = [](const char* of, const char* description) {
        return json{{"type", "array"}, {"items", {{"type", of}}}, {"description", description}};
    };
    std::vector<std::string> themes;
    for (const auto& theme : deck_themes()) themes.push_back(theme.id);
    json properties = json::object();
    properties["action"] = choice({"set_text", "replace_text", "format", "set_position", "add_shape", "delete_shape", "copy_shape",
        "group", "ungroup", "add_picture", "crop_picture", "add_table", "add_table_row", "delete_table_row", "add_table_column",
        "delete_table_column", "add_chart", "set_chart_data", "set_theme", "set_background", "set_layout", "set_notes", "add_slide",
        "duplicate_slide", "delete_slide", "move_slide"}, "");
    properties["slide"] = field("integer", "Slide number from 1. replace_text and set_background cover the whole deck without it; "
                                           "add_slide inserts after it.");
    properties["shape"] = field("integer", "Shape id. With add_picture: the picture or empty placeholder to fill.");
    properties["shapes"] = list("integer", "Shape ids for group and copy_shape.");
    properties["row"] = field("integer", "Table row from 1; add_table_row inserts after it.");
    properties["column"] = field("integer", "Table column from 1; add_table_column inserts after it.");
    properties["text"] = field("string", "set_text, set_notes, add_shape: the full text, one paragraph per line, leading "
                                         "tabs for the outline level. Unchanged text keeps its formatting.");
    properties["texts"] = list("string", "add_slide: text for the placeholders in order, title first. Table rows and columns: the new cells.");
    properties["find"] = field("string", "replace_text: text within one paragraph.");
    properties["replace"] = plain("string");
    properties["match"] = field("string", "format: style only this text.");
    properties["bold"] = plain("boolean");
    properties["italic"] = plain("boolean");
    properties["underline"] = plain("boolean");
    properties["size"] = field("number", "Font size in points.");
    properties["color"] = field("string", "Text color #RRGGBB.");
    properties["font"] = plain("string");
    properties["align"] = choice({"left", "center", "right", "justify"}, "");
    properties["fill"] = field("string", "Shape or background fill, #RRGGBB or none.");
    properties["outline"] = field("string", "#RRGGBB or none.");
    properties["outline_width"] = field("number", "Points.");
    properties["x"] = field("number", "x, y, width and height are pixels on the slide.");
    for (const auto* name : {"y", "width", "height"}) properties[name] = plain("number");
    properties["rotation"] = field("number", "Degrees clockwise.");
    properties["geometry"] = choice(geometry_names(), "add_shape: leave out for a plain text box.");
    properties["image"] = field("string", "Path of a PNG, JPEG or GIF file.");
    properties["crop_left"] = field("number", "crop_*: percent of the original picture cut off on that side.");
    for (const auto* name : {"crop_top", "crop_right", "crop_bottom"}) properties[name] = plain("number");
    properties["rows"] = {{"type", "array"}, {"items", {{"type", "array"}, {"items", plain("string")}}},
                          {"description", "add_table: cell texts row by row, header first."}};
    properties["chart"] = choice({"column", "bar", "line", "pie", "doughnut", "area"}, "");
    properties["stacked"] = plain("boolean");
    properties["title"] = field("string", "Chart title.");
    properties["categories"] = list("string", "Chart labels.");
    properties["series"] = {{"type", "array"}, {"description", "One value per category."}, {"items", {{"type", "object"},
        {"properties", {{"name", plain("string")}, {"values", {{"type", "array"}, {"items", plain("number")}}}}}}}};
    properties["theme"] = choice(themes, "set_theme: colors and fonts of the whole deck.");
    properties["layout"] = field("string", "Layout name for add_slide (default: like the previous slide, or a content layout after a title slide) and set_layout.");
    properties["to"] = field("integer", "move_slide: the new number. copy_shape: the slide to copy to.");

    json item = plain("object");
    item["properties"] = std::move(properties);
    item["required"] = json::array({"action"});
    json schema = plain("array");
    schema["minItems"] = 1;
    schema["items"] = std::move(item);
    return schema;
}

} // namespace acecode::slides
