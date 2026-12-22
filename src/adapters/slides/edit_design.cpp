// 整体外观:主题、背景、换版式。
#include "edit_common.hpp"

#include "deck_pages.hpp"
#include "deck_template.hpp"
#include "ooxml/package_parts.hpp"

#include <algorithm>

namespace acecode::slides::edit {
namespace {

bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

std::vector<std::string> masters(const PptxPackage& package) {
    std::vector<std::string> out;
    for (const auto& link : package.relationships(package.presentation_part())) {
        if (!link.external && ends_with(link.type, "/slideMaster") && package.has(link.target)) out.push_back(link.target);
    }
    return out;
}

void write_edits(PptxPackage& package, const std::string& part, const std::string& raw, std::vector<XmlEdit> edits) {
    auto next = apply_xml_edits(raw, std::move(edits));
    if (!next) fail("the change does not fit the file's structure");
    package.write(part, declare_prefixes(std::move(*next)));
}

// 占位符分三类:标题、正文、其它(图片、表格、日期页脚)。换版式时同类的依次对上。
std::string family(const std::string& type) {
    if (type == "title" || type == "ctrTitle") return "title";
    if (type == "body" || type == "content" || type == "obj" || type == "subTitle") return "body";
    return type;
}

bool is_footer(const std::string& type) { return type == "dt" || type == "ftr" || type == "sldNum"; }

void set_slide_background(PptxPackage& package, const std::string& part, const std::string& color) {
    const auto raw = package.read(part);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    const int content = doc ? doc->child(doc->root(), "cSld") : -1;
    if (content < 0) fail("the slide cannot be read");
    const int old = doc->child(content, "bg");
    const std::string xml = color.empty() ? std::string{}
        : "<p:bg xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\" "
          "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\"><p:bgPr>" + solid_fill("a:", color) + "<a:effectLst/></p:bgPr></p:bg>";
    const auto spot = doc->node(content).open_end;
    write_edits(package, part, *raw, {old >= 0 ? XmlEdit{doc->node(old).begin, doc->node(old).end, xml} : XmlEdit{spot, spot, xml}});
}

} // namespace

Done set_theme(PptxPackage& package, const json& edit) {
    const auto id = optional_text(edit, "theme");
    const auto font = optional_text(edit, "font");
    if (id.empty() && font.empty()) fail("give theme or font");
    const auto* preset = id.empty() ? nullptr : find_deck_theme(id);
    if (!id.empty() && !preset) fail("unknown theme \"" + id + "\"");
    bool changed = false;
    for (const auto& master : masters(package)) {
        const auto part = related_part(package, master, "/theme");
        const auto raw = part.empty() ? std::nullopt : package.read(part);
        const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
        const int elements = doc ? doc->child(doc->root(), "themeElements") : -1;
        const int colors = elements < 0 ? -1 : doc->child(elements, "clrScheme");
        const int fonts = elements < 0 ? -1 : doc->child(elements, "fontScheme");
        if (colors < 0 || fonts < 0) continue;
        const auto prefix = name_prefix(doc->node(colors));
        DeckTheme theme = preset ? *preset : DeckTheme{};
        if (!font.empty()) {
            theme.name = "Custom";
            theme.heading_latin = theme.heading_east_asian = theme.body_latin = theme.body_east_asian = xml_escape_attribute(font);
        }
        std::vector<XmlEdit> edits{{doc->node(fonts).begin, doc->node(fonts).end, font_scheme_xml(theme, prefix)}};
        if (preset) {
            theme.name = preset->name;
            edits.push_back({doc->node(colors).begin, doc->node(colors).end, color_scheme_xml(theme, prefix)});
        }
        write_edits(package, part, *raw, std::move(edits));
        changed = true;
        if (!preset) continue;
        // 深色外观靠母版把「背景」指到深色、「文字」指到浅色。
        const auto master_raw = package.read(master);
        const auto master_doc = master_raw ? XmlDocument::parse(*master_raw) : std::nullopt;
        const int map = master_doc ? master_doc->child(master_doc->root(), "clrMap") : -1;
        if (map < 0) continue;
        const auto& node = master_doc->node(map);
        write_edits(package, master, *master_raw, {
            set_attribute_edit(node, "bg1", preset->dark ? "dk1" : "lt1"), set_attribute_edit(node, "tx1", preset->dark ? "lt1" : "dk1"),
            set_attribute_edit(node, "bg2", preset->dark ? "dk2" : "lt2"), set_attribute_edit(node, "tx2", preset->dark ? "lt2" : "dk2")});
    }
    if (!changed) fail("this file has no theme to change");
    return "theme changed for the whole deck";
}

Done set_background(PptxPackage& package, const json& edit) {
    require_transitional(package);
    const auto color = text_param(edit, "fill") == "none" ? std::string{} : color_param(edit, "fill");
    if (present(edit, "slide")) {
        const auto index = slide_param(edit, package);
        set_slide_background(package, package.slides()[index], color);
        return "slide " + std::to_string(index + 1) + ": background set";
    }
    for (const auto& part : package.slides()) set_slide_background(package, part, color);
    return "background set on every slide";
}

Done set_layout(PptxPackage& package, const json& edit) {
    require_transitional(package);
    const auto index = slide_param(edit, package);
    const auto wanted = text_param(edit, "layout");
    const auto slide = open_slide(package, index);
    std::string layout_part;
    std::string names;
    for (const auto& item : layouts(package)) {
        if (item.name == wanted && layout_part.empty()) layout_part = item.part;
        names += (names.empty() ? "\"" : ", \"") + item.name + "\"";
    }
    if (layout_part.empty()) fail("there is no layout \"" + wanted + "\"; available: " + names);
    const auto layout = load_slide(package, layout_part);
    if (!layout) fail("the layout cannot be read");
    if (layout_part == slide.layout_part) return "slide " + std::to_string(index + 1) + " already uses this layout";

    // 新版式的占位符,每个最多用一次。
    std::vector<const ShapeInfo*> free;
    for (const auto& shape : layout->shapes) {
        if (!shape.placeholder.empty() && shape.depth == 0 && !is_footer(shape.placeholder)) free.push_back(&shape);
    }
    std::vector<XmlEdit> edits;
    for (const auto& shape : slide.shapes) {
        if (shape.placeholder.empty() || shape.depth > 0 || shape.alternate || is_footer(shape.placeholder)) continue;
        const auto match = std::find_if(free.begin(), free.end(),
            [&shape](const ShapeInfo* item) { return family(item->placeholder) == family(shape.placeholder); });
        const int holder = slide.doc.descendant(shape.node, "ph");
        if (match != free.end()) {
            const auto& model = layout->doc.node(layout->doc.descendant((*match)->node, "ph"));
            std::string xml = "<" + std::string(slide.doc.node(holder).name);
            for (const auto name : {"type", "orient", "sz", "idx"}) {
                if (const auto* found = model.attribute(name)) xml += " " + std::string(name) + "=\"" + std::string(found->raw_value) + "\"";
            }
            edits.push_back({slide.doc.node(holder).begin, slide.doc.node(holder).end, xml + "/>"});
            // 位置改用新版式的。
            if (const int own = transform_node(slide.doc, shape.node); own >= 0 && slide.doc.node(shape.node).local != "graphicFrame") {
                edits.push_back(remove_node_edit(slide.doc.node(own)));
            }
            free.erase(match);
            continue;
        }
        const bool empty = shape.kind == "text" && shape.text_body >= 0 && body_text(slide.doc, shape.text_body).empty();
        if (empty) {
            edits.push_back(remove_node_edit(slide.doc.node(shape.node)));
            continue;
        }
        // 新版式没有地方放它:留在原处,写上自己的位置。
        edits.push_back(set_attribute_edit(slide.doc.node(holder), "idx", "4294967295"));
        const int properties = slide.doc.child(shape.node, "spPr");
        if (properties >= 0 && shape.rect && transform_node(slide.doc, shape.node) < 0) {
            const auto& node = slide.doc.node(properties);
            edits.push_back({node.begin, node.end, with_child(node_xml(slide.doc, properties), shape_property_order(), {"xfrm"}, "xfrm",
                                                              transform_xml("a:", *shape.rect))});
        }
    }
    int id = next_shape_id(slide);
    std::string added;
    for (const auto* shape : free) {
        added += placeholder_shape(layout->doc.node(layout->doc.descendant(shape->node, "ph")), id, shape->name + " " + std::to_string(id - 1));
        ++id;
    }
    const int tree = slide.doc.descendant(slide.doc.root(), "spTree");
    const int tail = slide.doc.child(tree, "extLst");
    const auto place = tail < 0 ? slide.doc.node(tree).close_begin : slide.doc.node(tail).begin;
    edits.push_back({place, place, std::move(added)});
    write_slide(package, slide, std::move(edits));
    std::map<std::string, std::string> links;
    for (const auto& link : package.relationships(slide.part)) if (ends_with(link.type, "/slideLayout")) links[link.id] = layout_part;
    retarget_relationships(package, slide.part, links);
    return "slide " + std::to_string(index + 1) + ": layout changed";
}

} // namespace acecode::slides::edit
