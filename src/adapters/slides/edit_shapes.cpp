// 对象的位置、旋转、增删、复制、组合。
#include "edit_common.hpp"

#include "ooxml/package_parts.hpp"
#include "pptx_check.hpp"

#include <algorithm>
#include <cmath>
#include <map>

namespace acecode::slides::edit {
namespace {

constexpr const char* kRelationNamespace = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
constexpr double kPasteOffset = 20;
constexpr double kPi = 3.14159265358979323846;
const std::vector<std::string> kGeometries{
    "rect", "roundRect", "ellipse", "triangle", "diamond", "rightArrow", "leftArrow", "upArrow", "downArrow", "chevron",
    "homePlate", "star5", "hexagon", "parallelogram", "wedgeRectCallout", "wedgeRoundRectCallout", "cloud", "line"};

bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

// 旋转之后在页面上占的范围。
ShapeRect visible_bounds(const ShapeInfo& shape) {
    const auto& r = *shape.rect;
    const double angle = shape.rotation * kPi / 180;
    const double w = std::abs(r.w * std::cos(angle)) + std::abs(r.h * std::sin(angle));
    const double h = std::abs(r.w * std::sin(angle)) + std::abs(r.h * std::cos(angle));
    return {r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h};
}

ShapeRect united(const std::vector<ShapeRect>& rects) {
    ShapeRect out = rects.front();
    for (const auto& r : rects) {
        const double right = std::max(out.x + out.w, r.x + r.w);
        const double bottom = std::max(out.y + out.h, r.y + r.h);
        out.x = std::min(out.x, r.x);
        out.y = std::min(out.y, r.y);
        out.w = right - out.x;
        out.h = bottom - out.y;
    }
    return out;
}

std::vector<XmlEdit> frame_edits(const XmlDocument& doc, int transform, const ShapeRect& rect) {
    const auto& offset = doc.node(doc.child(transform, "off"));
    const auto& extent = doc.node(doc.child(transform, "ext"));
    return {set_attribute_edit(offset, "x", whole_text(rect.x)), set_attribute_edit(offset, "y", whole_text(rect.y)),
            set_attribute_edit(extent, "cx", whole_text(rect.w)), set_attribute_edit(extent, "cy", whole_text(rect.h))};
}

bool has_frame(const XmlDocument& doc, int transform) {
    return transform >= 0 && doc.child(transform, "off") >= 0 && doc.child(transform, "ext") >= 0;
}

ShapeRect to_local(const ShapeInfo& shape, const ShapeRect& page) {
    return {(page.x - shape.origin_x) / shape.scale_x, (page.y - shape.origin_y) / shape.scale_y,
            page.w / shape.scale_x, page.h / shape.scale_y};
}

// 成员动过之后,外面各层组合的边框重新贴合成员。成员在页面上的位置不变。
void refit_groups(PptxPackage& package, std::size_t index, int shape_id) {
    const auto first = open_slide(package, index);
    const auto* start = first.find(shape_id);
    for (int at = start ? start->parent : -1; at >= 0;) {
        const auto slide = open_slide(package, index); // 里层改完,外层要按新的算
        const auto& group = slide.shapes[static_cast<std::size_t>(at)];
        std::vector<ShapeRect> members;
        for (const auto& shape : slide.shapes) if (shape.parent == at && shape.rect) members.push_back(visible_bounds(shape));
        const int transform = transform_node(slide.doc, group.node);
        const int child_offset = transform < 0 ? -1 : slide.doc.child(transform, "chOff");
        const int child_extent = transform < 0 ? -1 : slide.doc.child(transform, "chExt");
        if (!members.empty() && group.rotation == 0 && !group.flipped && child_offset >= 0 && child_extent >= 0) {
            const auto page = united(members);
            // 成员的坐标系不变,只是组合取其中新的一块。
            const auto& sample = *std::find_if(slide.shapes.begin(), slide.shapes.end(), [at](const ShapeInfo& s) { return s.parent == at; });
            const auto inner = to_local(sample, page);
            auto edits = frame_edits(slide.doc, transform, to_local(group, page));
            edits.push_back(set_attribute_edit(slide.doc.node(child_offset), "x", whole_text(inner.x)));
            edits.push_back(set_attribute_edit(slide.doc.node(child_offset), "y", whole_text(inner.y)));
            edits.push_back(set_attribute_edit(slide.doc.node(child_extent), "cx", whole_text(inner.w)));
            edits.push_back(set_attribute_edit(slide.doc.node(child_extent), "cy", whole_text(inner.h)));
            write_slide(package, slide, std::move(edits));
        }
        at = group.parent;
    }
}

// 复制出来的一段 XML 里,对象编号换成新的,连接线跟着换。
std::string renumbered(const std::string& xml, int& next_id, bool same_slide) {
    const auto doc = XmlDocument::parse(xml);
    if (!doc) fail("the shape cannot be copied");
    std::map<std::string, std::string> ids;
    std::vector<XmlEdit> edits;
    for (const int node : doc->descendants(doc->root(), "cNvPr")) {
        // 兼容写法里同一个对象出现两次,编号要仍然相同。
        const auto [found, fresh] = ids.emplace(doc->node(node).value("id"), std::string{});
        if (fresh) found->second = std::to_string(next_id++);
        edits.push_back(set_attribute_edit(doc->node(node), "id", found->second));
    }
    for (const auto end : {"stCxn", "endCxn"}) {
        for (const int node : doc->descendants(doc->root(), end)) {
            const auto found = ids.find(doc->node(node).value("id"));
            if (found != ids.end()) edits.push_back(set_attribute_edit(doc->node(node), "id", found->second));
            else if (!same_slide) edits.push_back(remove_node_edit(doc->node(node)));
        }
    }
    auto out = apply_xml_edits(xml, std::move(edits));
    if (!out) fail("the shape cannot be copied");
    return std::move(*out);
}

bool can_be_shared(std::string_view type) {
    for (const auto kind : {"/image", "/hyperlink", "/slide", "/video", "/audio", "/media"}) if (ends_with(type, kind)) return true;
    return false;
}

// 复制出来的一段 XML 用到的图片、图表、链接,在目标页上各建一条关系;图表和 SmartArt 连内容一起复制。
// source 是原来那份文件,与 package 可以是同一份。
std::string relinked(const PptxPackage& source, PptxPackage& package, const std::string& xml, const std::string& from, const std::string& to) {
    auto doc = XmlDocument::parse(xml);
    if (!doc) fail("the shape cannot be copied");
    std::map<std::string, Relationship> links;
    for (auto& link : source.relationships(from)) links[link.id] = link;
    const bool foreign = &source != &package;
    std::map<std::string, std::string> renamed;
    const auto bring = [&source, &package, &links, &renamed, &to, foreign](const std::string& id) -> std::string {
        const auto found = links.find(id);
        if (found == links.end()) return {};
        if (const auto done = renamed.find(id); done != renamed.end()) return done->second;
        const auto& link = found->second;
        auto target = link.target;
        if (!link.external && foreign) target = import_part(source, link.target, package, can_be_shared(link.type));
        else if (!link.external && !can_be_shared(link.type)) target = clone_part(package, link.target);
        if (target.empty()) fail("the shape depends on other slides and cannot be copied");
        return renamed[id] = add_relationship(package, to, link.type, target, link.external);
    };
    std::vector<XmlEdit> edits;
    for (std::size_t i = 0; i < doc->nodes().size(); ++i) {
        const auto& node = doc->node(static_cast<int>(i));
        const auto prefix = doc->prefix_for(static_cast<int>(i), kRelationNamespace);
        for (const auto& attribute : node.attributes) {
            const auto colon = attribute.name.find(':');
            if (!prefix || colon == std::string_view::npos || attribute.name.substr(0, colon) != *prefix) continue;
            const auto id = xml_unescape(attribute.raw_value);
            if (const auto link = links.find(id); foreign && link != links.end() && ends_with(link->second.type, "/slide")) {
                edits.push_back(remove_node_edit(node)); // 跳到某一页的链接,换了文件就没有那一页了
                break;
            }
            const auto next = bring(id);
            if (next.empty()) continue;
            edits.push_back({attribute.begin, attribute.end, std::string(attribute.name) + "=\"" + next + "\""});
        }
    }
    auto out = apply_xml_edits(xml, std::move(edits));
    if (!out) fail("the shape cannot be copied");
    // SmartArt 的数据部件里还记着「画好的样子」是页面的哪条关系,也要跟着换。
    for (const auto& [old, fresh] : std::map<std::string, std::string>(renamed)) {
        if (!ends_with(links[old].type, "/diagramData")) continue;
        for (const auto& link : package.relationships(to)) {
            if (link.id != fresh) continue;
            const auto raw = package.read(link.target);
            const auto data = raw ? XmlDocument::parse(*raw) : std::nullopt;
            const int extension = data ? data->descendant(data->root(), "dataModelExt") : -1;
            if (extension < 0) continue;
            const auto drawing = bring(data->node(extension).value("relId"));
            if (drawing.empty()) continue;
            if (auto next = apply_xml_edits(*raw, {set_attribute_edit(data->node(extension), "relId", drawing)})) {
                package.write(link.target, std::move(*next));
            }
        }
    }
    return std::move(*out);
}

// 给片段补上这一页声明过的命名空间,单独拿出来也能解析、也能放进别的页。
std::string standalone(const SlideModel& slide, int node) {
    auto xml = node_xml(slide.doc, node);
    const auto doc = XmlDocument::parse(xml);
    if (!doc) fail("the shape cannot be copied");
    std::string declarations;
    std::set<std::string_view> seen;
    for (const auto& attribute : doc->node(0).attributes) seen.insert(attribute.name);
    for (int at = slide.doc.node(node).parent; at >= 0; at = slide.doc.node(at).parent) {
        for (const auto& attribute : slide.doc.node(at).attributes) {
            if (attribute.name.substr(0, 6) != "xmlns:" || !seen.insert(attribute.name).second) continue;
            declarations += " " + std::string(attribute.name) + "=\"" + std::string(attribute.raw_value) + "\"";
        }
    }
    xml.insert(1 + doc->node(0).name.size(), declarations);
    return xml;
}

} // namespace

const std::vector<std::string>& geometry_names() { return kGeometries; }

Done set_position(PptxPackage& package, const json& edit) {
    const auto target = find_target(edit, package);
    require_plain(target);
    const auto& shape = *target.shape;
    const auto& doc = target.slide.doc;
    if (!shape.rect) fail(target.where + " has no position");
    const bool moves = present(edit, "x") || present(edit, "y") || present(edit, "width") || present(edit, "height");
    const bool turns = present(edit, "rotation") || present(edit, "flip_horizontal") || present(edit, "flip_vertical");
    if (!moves && !turns) fail("give x, y, width, height or rotation");
    if (shape.kind == "table" && (present(edit, "width") || present(edit, "height"))) {
        fail(target.where + " is a table; only x and y can be changed");
    }
    const auto local = doc.node(shape.node).local;
    if (turns && local == "graphicFrame") fail(target.where + " is a " + shape.kind + " and cannot be rotated");
    for (int at = shape.parent; at >= 0; at = target.slide.shapes[static_cast<std::size_t>(at)].parent) {
        const auto& group = target.slide.shapes[static_cast<std::size_t>(at)];
        if (group.rotation != 0 || group.flipped) fail(target.where + " is inside a rotated group; ungroup it first");
    }
    auto rect = *shape.rect;
    if (present(edit, "x")) rect.x = emu(number_param(edit, "x"));
    if (present(edit, "y")) rect.y = emu(number_param(edit, "y"));
    if (present(edit, "width")) rect.w = emu(number_param(edit, "width"));
    if (present(edit, "height")) rect.h = emu(number_param(edit, "height"));
    if (rect.w < 0 || rect.h < 0) fail("width and height must not be negative");

    const int holder = local == "graphicFrame" ? shape.node : doc.child(shape.node, local == "grpSp" ? "grpSpPr" : "spPr");
    if (holder < 0) fail(target.where + " cannot be moved");
    const int transform = transform_node(doc, shape.node);
    if (!has_frame(doc, transform)) { // 位置来自版式的占位符,先写一份自己的
        const auto& children = doc.node(holder).children;
        const auto prefix = children.empty() ? std::string("a:") : name_prefix(doc.node(children.front()));
        write_node(package, target.slide, holder,
                   with_child(node_xml(doc, holder), shape_property_order(), {"xfrm"}, "xfrm", transform_xml(prefix, rect)));
        return turns ? set_position(package, edit) : target.where + ": moved";
    }
    // 只改数字,组合内部的坐标系和没提到的旋转、翻转都留着。
    auto edits = frame_edits(doc, transform, to_local(shape, rect));
    if (present(edit, "rotation")) {
        const auto degrees = std::fmod(std::fmod(number_param(edit, "rotation"), 360) + 360, 360);
        edits.push_back(set_attribute_edit(doc.node(transform), "rot", whole_text(degrees * 60000)));
    }
    for (const auto& [name, attribute] : {std::pair{"flip_horizontal", "flipH"}, std::pair{"flip_vertical", "flipV"}}) {
        if (const auto flag = flag_param(edit, name)) edits.push_back(set_attribute_edit(doc.node(transform), attribute, *flag ? "1" : "0"));
    }
    write_slide(package, target.slide, std::move(edits));
    if (shape.depth > 0) refit_groups(package, slide_param(edit, package), shape.id);
    return target.where + (moves ? ": moved" : ": rotated");
}

Done add_shape(PptxPackage& package, const json& edit, DeckEditResult& result) {
    require_transitional(package);
    const auto index = slide_param(edit, package);
    const auto geometry = optional_text(edit, "geometry");
    const bool box = geometry.empty();
    if (!box && std::find(kGeometries.begin(), kGeometries.end(), geometry) == kGeometries.end()) fail("unknown geometry \"" + geometry + "\"");
    const auto text = box ? text_param(edit, "text") : optional_text(edit, "text");
    const bool line = geometry == "line";
    ShapeRect rect;
    std::string flips;
    if (line) { // 横线、竖线有一边是 0
        rect = {emu(number_param(edit, "x")), emu(number_param(edit, "y")), emu(number_param(edit, "width")), emu(number_param(edit, "height"))};
        if (rect.w == 0 && rect.h == 0) fail("a line needs a width or a height");
        // 线从 (x, y) 画到 (x + width, y + height):往左、往上画时宽高是负的,PowerPoint 的写法是正的框加翻转。
        // 不接受负数时模型会改成「转 180 度」,斜线方向就反了(2026-12-11 真实模型实测)。
        if (rect.w < 0) {
            rect.x += rect.w;
            rect.w = -rect.w;
            flips += " flipH=\"1\"";
        }
        if (rect.h < 0) {
            rect.y += rect.h;
            rect.h = -rect.h;
            flips += " flipV=\"1\"";
        }
    } else {
        rect = rect_param(edit);
    }
    const auto slide = open_slide(package, index);
    const int id = next_shape_id(slide);
    const auto number = std::to_string(id);
    result.created = {id};
    if (line) {
        append_shape(package, slide, "<p:cxnSp><p:nvCxnSpPr><p:cNvPr id=\"" + number + "\" name=\"Line " + std::to_string(id - 1) +
            "\"/><p:cNvCxnSpPr/><p:nvPr/></p:nvCxnSpPr><p:spPr>" + transform_xml("a:", rect).insert(std::string_view("<a:xfrm").size(), flips) +
            "<a:prstGeom prst=\"line\"><a:avLst/></a:prstGeom><a:ln w=\"19050\"><a:solidFill><a:schemeClr val=\"accent1\"/></a:solidFill></a:ln>"
            "</p:spPr></p:cxnSp>");
    } else {
        const std::string look = box
            ? "<a:noFill/></p:spPr><p:txBody><a:bodyPr wrap=\"square\" rtlCol=\"0\"><a:normAutofit/></a:bodyPr><a:lstStyle/>"
              "<a:p><a:endParaRPr/></a:p></p:txBody>"
            : "<a:solidFill><a:schemeClr val=\"accent1\"/></a:solidFill><a:ln><a:noFill/></a:ln></p:spPr><p:txBody>"
              "<a:bodyPr rtlCol=\"0\" anchor=\"ctr\"/><a:lstStyle/><a:p><a:pPr algn=\"ctr\"/><a:endParaRPr><a:solidFill>"
              "<a:schemeClr val=\"lt1\"/></a:solidFill></a:endParaRPr></a:p></p:txBody>";
        append_shape(package, slide, "<p:sp><p:nvSpPr><p:cNvPr id=\"" + number + "\" name=\"" + (box ? "TextBox " : "Shape ") +
            std::to_string(id - 1) + "\"/><p:cNvSpPr" + (box ? " txBox=\"1\"" : "") + "/><p:nvPr/></p:nvSpPr><p:spPr>" +
            transform_xml("a:", rect) + "<a:prstGeom prst=\"" + (box ? "rect" : geometry) + "\"><a:avLst/></a:prstGeom>" + look + "</p:sp>");
    }
    json step = edit;
    step["shape"] = id;
    step.erase("match");
    if (!line) {
        if (!text.empty()) set_text(package, step, result);
        if (const auto style = text_format(edit); !style.empty()) format_text(package, step, style);
    }
    if (has_shape_style(edit)) format_shape(package, step);
    if (present(edit, "rotation") && number_param(edit, "rotation") != 0) {
        set_position(package, json{{"action", "set_position"}, {"slide", index + 1}, {"shape", id}, {"rotation", edit["rotation"]}});
    }
    return "slide " + std::to_string(index + 1) + ": added shape " + number;
}

Done delete_shape(PptxPackage& package, const json& edit) {
    const auto target = find_target(edit, package);
    const auto& shapes = target.slide.shapes;
    const auto before = reachable_parts(package);
    // 组合里的最后一个成员删掉后,空组合一起去掉。
    const auto* victim = target.shape;
    const auto siblings = [&shapes](int parent) {
        return std::count_if(shapes.begin(), shapes.end(), [parent](const ShapeInfo& shape) { return shape.parent == parent; });
    };
    while (victim->parent >= 0 && siblings(victim->parent) == 1) victim = &shapes[static_cast<std::size_t>(victim->parent)];
    const int neighbor = victim->parent < 0 ? -1 : std::find_if(shapes.begin(), shapes.end(), [victim](const ShapeInfo& shape) {
        return shape.parent == victim->parent && &shape != victim;
    })->id;
    write_slide(package, target.slide, {remove_node_edit(target.slide.doc.node(victim->container))});
    drop_unused_parts(package, target.slide, before);
    if (neighbor >= 0) refit_groups(package, slide_param(edit, package), neighbor);
    return target.where + ": deleted";
}

Done copy_shapes(PptxPackage& package, const json& edit, const DeckEditOptions& options, DeckEditResult& result) {
    const auto& origin = options.copied_from ? *options.copied_from : package;
    if (options.copied_from) {
        require_transitional(origin);
        require_transitional(package);
    }
    const auto from = slide_param(edit, origin);
    const auto to = present(edit, "to") ? slide_param(edit, package, "to") : from;
    const auto source = open_slide(origin, from);
    const auto shapes = find_shapes(edit, source, from);
    const bool same_slide = !options.copied_from && from == to;
    const double dx = emu(number_or(edit, "dx", same_slide ? kPasteOffset : 0));
    const double dy = emu(number_or(edit, "dy", same_slide ? kPasteOffset : 0));
    std::string ids;
    result.created.clear();
    for (const auto* shape : shapes) {
        if (shape->depth > 0) fail("shape " + std::to_string(shape->id) + " is inside a group; copy the group instead");
        if (shape->kind == "object") fail("shape " + std::to_string(shape->id) + " is an embedded object and cannot be copied here");
        const auto target = open_slide(package, to);
        const int first = next_shape_id(target);
        int next = first;
        auto xml = renumbered(standalone(source, shape->container), next, same_slide);
        xml = relinked(origin, package, xml, source.part, target.part);
        // 移开一点;占位符副本写上自己的位置,编号用「不对应版式」的那个约定值。
        const auto doc = XmlDocument::parse(xml);
        if (!doc) fail("the shape cannot be copied");
        std::vector<XmlEdit> edits;
        for (const int holder : doc->descendants(doc->root(), "ph")) edits.push_back(set_attribute_edit(doc->node(holder), "idx", "4294967295"));
        if (shape->rect && !shape->alternate) {
            const auto rect = ShapeRect{shape->rect->x + dx, shape->rect->y + dy, shape->rect->w, shape->rect->h};
            const int transform = transform_node(*doc, doc->root());
            if (has_frame(*doc, transform)) {
                for (auto& item : frame_edits(*doc, transform, rect)) edits.push_back(std::move(item));
            } else if (const int holder = doc->child(doc->root(), "spPr"); holder >= 0) {
                const auto& node = doc->node(holder);
                edits.push_back({node.begin, node.end, with_child(node_xml(*doc, holder), shape_property_order(), {"xfrm"}, "xfrm",
                                                                  transform_xml("a:", rect))});
            }
        }
        auto moved = apply_xml_edits(xml, std::move(edits));
        if (!moved) fail("the shape cannot be copied");
        const int tree = target.doc.descendant(target.doc.root(), "spTree");
        const int tail = target.doc.child(tree, "extLst");
        const auto place = tail < 0 ? target.doc.node(tree).close_begin : target.doc.node(tail).begin;
        // 关系是在 target 读进来之后加的,页面内容没变,位置仍然有效。
        write_slide(package, target, {{place, place, std::move(*moved)}});
        ids += (ids.empty() ? "" : ", ") + std::to_string(first);
        result.created.push_back(first);
    }
    return "slide " + std::to_string(to + 1) + ": copied as shape " + ids;
}

Done group_shapes(PptxPackage& package, const json& edit, DeckEditResult& result) {
    require_transitional(package);
    const auto index = slide_param(edit, package);
    const auto slide = open_slide(package, index);
    const auto shapes = find_shapes(edit, slide, index);
    if (shapes.size() < 2) fail("give at least two shapes to group");
    std::vector<ShapeRect> rects;
    std::set<int> ids;
    for (const auto* shape : shapes) {
        const auto name = "shape " + std::to_string(shape->id);
        if (shape->depth > 0) fail(name + " is already inside a group");
        if (shape->alternate) fail(name + " is stored in two variants and cannot be grouped here");
        if (!shape->placeholder.empty()) fail(name + " is a placeholder and cannot be grouped");
        if (shape->kind == "table") fail(name + " is a table and cannot be grouped");
        if (!shape->rect) fail(name + " has no position");
        rects.push_back(visible_bounds(*shape));
        ids.insert(shape->id);
    }
    const auto bounds = united(rects);
    const int id = next_shape_id(slide);
    result.created = {id};
    const auto box = transform_xml("a:", bounds);
    const std::string inner = "<a:chOff x=\"" + whole_text(bounds.x) + "\" y=\"" + whole_text(bounds.y) + "\"/><a:chExt cx=\"" +
                              whole_text(bounds.w) + "\" cy=\"" + whole_text(bounds.h) + "\"/></a:xfrm>";
    std::string xml = "<p:grpSp xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
        "xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\"><p:nvGrpSpPr><p:cNvPr id=\"" + std::to_string(id) +
        "\" name=\"Group " + std::to_string(id - 1) + "\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr>" +
        box.substr(0, box.rfind("</a:xfrm>")) + inner + "</p:grpSpPr>";
    std::vector<XmlEdit> edits;
    for (const auto* shape : shapes) {
        xml += node_xml(slide.doc, shape->node);
        edits.push_back(remove_node_edit(slide.doc.node(shape->node)));
    }
    edits.back().replacement = xml + "</p:grpSp>"; // 放在最上面那个成员原来的层级
    write_slide(package, slide, std::move(edits));
    drop_animations(package, slide.part, ids);
    return "slide " + std::to_string(index + 1) + ": grouped as shape " + std::to_string(id);
}

Done ungroup_shape(PptxPackage& package, const json& edit, DeckEditResult& result) {
    const auto target = find_target(edit, package);
    require_plain(target);
    if (target.shape->kind != "group") fail(target.where + " is not a group");
    require_top_level(target, "ungroup the outer group first");
    if (target.shape->rotation != 0 || target.shape->flipped) fail(target.where + " is rotated; set its rotation to 0 first");
    const auto& doc = target.slide.doc;
    const int self = static_cast<int>(target.shape - target.slide.shapes.data());
    // 成员用「跟组合一样的填充」时,拆开后换成组合的那种。
    const int properties = doc.child(target.shape->node, "grpSpPr");
    std::string fill;
    for (const auto kind : fill_kinds()) {
        const int node = properties < 0 ? -1 : doc.child(properties, kind);
        if (node >= 0) fill = node_xml(doc, node);
    }
    std::string xml;
    std::string ids;
    result.created.clear();
    for (const auto& shape : target.slide.shapes) {
        if (shape.parent != self) continue;
        const auto piece = standalone(target.slide, shape.container);
        const auto part = XmlDocument::parse(piece);
        const int transform = part && !shape.alternate ? transform_node(*part, part->root()) : -1;
        if (!part || !shape.rect || !has_frame(*part, transform)) fail(target.where + " contains something that cannot be ungrouped here");
        auto edits = frame_edits(*part, transform, *shape.rect);
        for (const int node : part->descendants(part->root(), "grpFill")) {
            if (!fill.empty()) edits.push_back({part->node(node).begin, part->node(node).end, fill});
        }
        auto next = apply_xml_edits(piece, std::move(edits));
        if (!next) fail(target.where + " cannot be ungrouped");
        xml += *next;
        ids += (ids.empty() ? "" : ", ") + std::to_string(shape.id);
        result.created.push_back(shape.id);
    }
    write_node(package, target.slide, target.shape->node, std::move(xml));
    return target.where + ": ungrouped into " + ids;
}

} // namespace acecode::slides::edit
