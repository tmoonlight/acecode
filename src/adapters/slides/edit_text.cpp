// 改文字和样式的指令。
#include "edit_common.hpp"

namespace acecode::slides::edit {
namespace {

const std::vector<std::string_view> kLineOrder{
    "noFill", "solidFill", "gradFill", "pattFill", "prstDash", "custDash", "round", "bevel", "miter",
    "headEnd", "tailEnd", "extLst"};

int body_of(const Target& target, const json& edit) {
    const auto& doc = target.slide.doc;
    if (target.shape->table >= 0) {
        if (!present(edit, "row") || !present(edit, "column")) fail(target.where + " is a table; give row and column");
        const int cell = table_cell(doc, target.shape->table, whole_param(edit, "row"), whole_param(edit, "column"));
        if (cell < 0) fail(target.where + " has no such cell");
        if (doc.node(cell).value("hMerge") == "1" || doc.node(cell).value("vMerge") == "1") {
            fail("that cell is covered by a merged cell");
        }
        const int body = doc.child(cell, "txBody");
        if (body < 0) fail("that cell cannot hold text");
        return body;
    }
    if (target.shape->text_body >= 0) return target.shape->text_body;
    if (target.shape->kind == "shape") fail(target.where + " holds no text; add a text box over it instead");
    fail(target.where + " is a " + target.shape->kind + "; its text cannot be changed here");
}

struct Paint {
    std::string kind;
    std::string xml;
};

Paint paint_param(const json& edit, const char* name, const std::string& prefix) {
    if (text_param(edit, name) == "none") return {"noFill", "<" + prefix + "noFill/>"};
    return {"solidFill", solid_fill(prefix, color_param(edit, name))};
}

} // namespace

Done set_text(PptxPackage& package, const json& edit, DeckEditResult& result) {
    const auto target = find_target(edit, package);
    require_plain(target);
    const int body = body_of(target, edit);
    std::string error;
    auto next = body_with_text(target.slide.doc, body, text_param(edit, "text"), &error);
    if (!next) fail(target.where + ": " + error);
    write_node(package, target.slide, body, std::move(*next));
    if (target.shape->table < 0) result.texts.emplace_back(target.slide.part, target.shape->id);
    return target.where + ": text set";
}

Done replace_text(PptxPackage& package, const json& edit) {
    const auto find = text_param(edit, "find");
    const auto replacement = text_param(edit, "replace");
    if (find.empty()) fail("find must not be empty");
    if (find.find('\n') != std::string::npos || replacement.find('\n') != std::string::npos) {
        fail("find and replace work inside one paragraph; use set_text to change paragraphs");
    }
    const bool one = present(edit, "slide");
    const auto first = one ? slide_param(edit, package) : 0;
    const auto last = one ? first + 1 : package.slides().size();
    int count = 0;
    std::string places;
    for (auto index = first; index < last; ++index) {
        const auto slide = open_slide(package, index);
        std::vector<int> bodies;
        for (const auto& shape : slide.shapes) {
            if (shape.alternate) continue;
            if (shape.text_body >= 0) bodies.push_back(shape.text_body);
            if (shape.table < 0) continue;
            for (const int body : slide.doc.descendants(shape.table, "txBody")) bodies.push_back(body);
        }
        std::vector<XmlEdit> edits;
        for (const int body : bodies) {
            int hits = 0;
            std::string error;
            auto next = body_with_replacement(slide.doc, body, find, replacement, hits, &error);
            if (!next) fail("slide " + std::to_string(index + 1) + ": " + error);
            if (!hits) continue;
            count += hits;
            edits.push_back({slide.doc.node(body).begin, slide.doc.node(body).end, std::move(*next)});
        }
        if (edits.empty()) continue;
        places += (places.empty() ? "" : ", ") + std::to_string(index + 1);
        write_slide(package, slide, std::move(edits));
    }
    if (!count) fail("\"" + find + "\" was not found in any text box or table" + (one ? " on that slide" : ""));
    return "replaced " + std::to_string(count) + (count == 1 ? " occurrence" : " occurrences") + " on slide " + places;
}

TextFormat text_format(const json& edit) {
    TextFormat out;
    out.bold = flag_param(edit, "bold");
    out.italic = flag_param(edit, "italic");
    out.underline = flag_param(edit, "underline");
    if (present(edit, "size")) {
        out.size = number_param(edit, "size");
        if (*out.size < 1 || *out.size > 4000) fail("size must be between 1 and 4000 points");
    }
    if (present(edit, "color")) out.color = color_param(edit, "color");
    if (present(edit, "font")) out.font = text_param(edit, "font");
    if (present(edit, "align")) {
        const auto align = text_param(edit, "align");
        if (align == "left") out.align = "l";
        else if (align == "center") out.align = "ctr";
        else if (align == "right") out.align = "r";
        else if (align == "justify") out.align = "just";
        else fail("align must be left, center, right or justify");
    }
    return out;
}

bool has_shape_style(const json& edit) {
    return present(edit, "fill") || present(edit, "outline") || present(edit, "outline_width");
}

void format_text(PptxPackage& package, const json& edit, const TextFormat& style) {
    const auto target = find_target(edit, package);
    const bool whole_table = target.shape->table >= 0 && !present(edit, "row") && !present(edit, "column");
    const auto bodies = whole_table ? target.slide.doc.descendants(target.shape->table, "txBody")
                                    : std::vector<int>{body_of(target, edit)};
    const auto match = optional_text(edit, "match");
    int count = 0;
    std::vector<XmlEdit> edits;
    for (const int body : bodies) {
        const auto& node = target.slide.doc.node(body);
        edits.push_back({node.begin, node.end, body_with_format(target.slide.doc, body, style, match, count)});
    }
    if (!count) fail(target.where + " does not contain \"" + match + "\"");
    write_slide(package, target.slide, std::move(edits));
}

void format_shape(PptxPackage& package, const json& edit) {
    const auto target = find_target(edit, package);
    const auto& doc = target.slide.doc;
    const auto local = doc.node(target.shape->node).local;
    const int properties = doc.child(target.shape->node, "spPr");
    if ((local != "sp" && local != "pic" && local != "cxnSp") || properties < 0) {
        fail(target.where + " is a " + target.shape->kind + "; its fill and outline cannot be changed here");
    }
    const auto& children = doc.node(properties).children;
    const auto prefix = children.empty() ? std::string("a:") : name_prefix(doc.node(children.front()));
    auto xml = node_xml(doc, properties);
    if (present(edit, "fill")) {
        if (local != "sp") fail(target.where + " has no fill to change");
        const auto paint = paint_param(edit, "fill", prefix);
        xml = with_child(xml, shape_property_order(), fill_kinds(), paint.kind, paint.xml);
    }
    if (present(edit, "outline") || present(edit, "outline_width")) {
        const int existing = doc.child(properties, "ln");
        auto line = existing < 0 ? "<" + prefix + "ln/>" : node_xml(doc, existing);
        if (present(edit, "outline_width")) {
            const auto width = number_param(edit, "outline_width");
            if (width < 0 || width > 1584) fail("outline_width must be between 0 and 1584 points");
            line = with_attribute(line, "w", whole_text(width * kEmuPerPoint));
        }
        if (present(edit, "outline")) {
            const auto paint = paint_param(edit, "outline", prefix);
            line = with_child(line, kLineOrder, fill_kinds(), paint.kind, paint.xml);
        }
        xml = with_child(xml, shape_property_order(), {"ln"}, "ln", line);
    }
    write_node(package, target.slide, properties, std::move(xml));
}

Done format(PptxPackage& package, const json& edit, DeckEditResult& result) {
    const auto style = text_format(edit);
    const bool shape_style = has_shape_style(edit);
    if (style.empty() && !shape_style) fail("nothing to change; give bold, size, color, fill or another style");
    const auto target = find_target(edit, package);
    require_plain(target);
    if (!style.empty()) format_text(package, edit, style);
    if (shape_style) format_shape(package, edit);
    if ((style.size || style.font) && target.shape->table < 0) result.texts.emplace_back(target.slide.part, target.shape->id);
    return target.where + ": formatted";
}

} // namespace acecode::slides::edit
