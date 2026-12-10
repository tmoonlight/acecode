#include "deck_edit.hpp"

#include "deck_model.hpp"
#include "deck_pages.hpp"
#include "deck_text.hpp"
#include "package_parts.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <nlohmann/json.hpp>
#include <set>

namespace acecode::slides {
namespace {

using nlohmann::json;

constexpr double kMaxNumber = 100000;
constexpr double kEmuPerPoint = 12700;
constexpr std::array<const char*, 8> kGeometries{
    "rect", "roundRect", "ellipse", "triangle", "diamond", "rightArrow", "chevron", "star5"};
const std::vector<std::string_view> kShapeOrder{
    "xfrm", "custGeom", "prstGeom", "noFill", "solidFill", "gradFill", "blipFill", "pattFill", "grpFill", "ln",
    "effectLst", "effectDag", "scene3d", "sp3d", "extLst"};
const std::vector<std::string_view> kLineOrder{
    "noFill", "solidFill", "gradFill", "pattFill", "prstDash", "custDash", "round", "bevel", "miter",
    "headEnd", "tailEnd", "extLst"};

// 参数不对或做不了;在 apply_deck_edits 里统一接住。
struct EditError {
    std::string message;
};
[[noreturn]] void fail(std::string message) { throw EditError{std::move(message)}; }

// ---- 读参数 ----

bool present(const json& edit, const char* name) { return edit.contains(name) && !edit[name].is_null(); }

std::string text_param(const json& edit, const char* name) {
    if (!present(edit, name)) fail(std::string(name) + " is required");
    if (!edit[name].is_string()) fail(std::string(name) + " must be a string");
    return edit[name].get<std::string>();
}

std::string optional_text(const json& edit, const char* name) {
    return present(edit, name) ? text_param(edit, name) : std::string{};
}

double number_param(const json& edit, const char* name) {
    if (!present(edit, name)) fail(std::string(name) + " is required");
    if (!edit[name].is_number()) fail(std::string(name) + " must be a number");
    const auto value = edit[name].get<double>();
    if (!std::isfinite(value) || std::abs(value) > kMaxNumber) fail(std::string(name) + " is out of range");
    return value;
}

int whole_param(const json& edit, const char* name) {
    if (!present(edit, name)) fail(std::string(name) + " is required");
    if (!edit[name].is_number()) fail(std::string(name) + " must be a whole number");
    const auto value = edit[name].get<double>(); // 形状编号可能很大,不受像素范围限制
    if (value != std::floor(value) || std::abs(value) > 2147483647.0) fail(std::string(name) + " must be a whole number");
    return static_cast<int>(value);
}

std::size_t slide_param(const json& edit, const PptxPackage& package, const char* name = "slide") {
    const auto value = whole_param(edit, name);
    const auto count = package.slides().size();
    if (value < 1 || static_cast<std::size_t>(value) > count) {
        fail("there is no slide " + std::to_string(value) + "; the deck has " + std::to_string(count));
    }
    return static_cast<std::size_t>(value) - 1;
}

std::string color_param(const json& edit, const char* name) {
    auto value = text_param(edit, name);
    if (!value.empty() && value.front() == '#') value.erase(0, 1);
    const bool hex = value.size() == 6 && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
    if (!hex) fail(std::string(name) + " must look like \"#1F4E79\"");
    std::transform(value.begin(), value.end(), value.begin(),
                   [](char c) { return c >= 'a' ? static_cast<char>(c - 'a' + 'A') : c; });
    return value;
}

std::optional<bool> flag_param(const json& edit, const char* name) {
    if (!present(edit, name)) return std::nullopt;
    if (!edit[name].is_boolean()) fail(std::string(name) + " must be true or false");
    return edit[name].get<bool>();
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

// ---- 找对象、写回 ----

double emu(double pixels) { return std::round(pixels * kEmuPerPixel); }
std::string whole_text(double value) { return std::to_string(std::llround(value)); }

struct Target {
    SlideModel slide;
    const ShapeInfo* shape = nullptr; // 指向 slide.shapes
    std::string where;
};

SlideModel open_slide(const PptxPackage& package, std::size_t index) {
    auto slide = load_slide(package, package.slides()[index]);
    if (!slide) fail("slide " + std::to_string(index + 1) + " cannot be read");
    return std::move(*slide);
}

Target find_target(const json& edit, const PptxPackage& package) {
    const auto index = slide_param(edit, package);
    const auto id = whole_param(edit, "shape");
    Target out{open_slide(package, index), nullptr,
               "slide " + std::to_string(index + 1) + " shape " + std::to_string(id)};
    out.shape = out.slide.find(id);
    if (!out.shape) {
        std::string known;
        for (const auto& shape : out.slide.shapes) known += (known.empty() ? "" : ", ") + std::to_string(shape.id);
        fail("slide " + std::to_string(index + 1) + " has no shape " + std::to_string(id) + "; it has " +
             (known.empty() ? std::string("none") : known));
    }
    return out;
}

void write_slide(PptxPackage& package, const SlideModel& slide, std::vector<XmlEdit> edits) {
    auto next = apply_xml_edits(slide.doc.text(), std::move(edits));
    if (!next) fail("the change does not fit the slide's structure");
    package.write(slide.part, declare_prefixes(std::move(*next)));
}

void write_node(PptxPackage& package, const SlideModel& slide, int node, std::string xml) {
    write_slide(package, slide, {{slide.doc.node(node).begin, slide.doc.node(node).end, std::move(xml)}});
}

// 兼容写法里同一个对象有两份内容,只改一份会不一致。
void require_plain(const Target& target) {
    if (target.shape->alternate) fail(target.where + " is stored in two variants and can only be deleted here");
}

void require_transitional(const PptxPackage& package) {
    if (!is_transitional(package)) fail("this file uses the strict Open XML variant; new content cannot be added");
}

// ---- 文字 ----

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

std::string set_text(PptxPackage& package, const json& edit) {
    const auto target = find_target(edit, package);
    require_plain(target);
    const int body = body_of(target, edit);
    std::string error;
    auto next = body_with_text(target.slide.doc, body, text_param(edit, "text"), &error);
    if (!next) fail(target.where + ": " + error);
    write_node(package, target.slide, body, std::move(*next));
    return target.where + ": text set";
}

std::string replace_text(PptxPackage& package, const json& edit) {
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

// ---- 样式 ----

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

struct Paint {
    std::string kind;
    std::string xml;
};

Paint paint_param(const json& edit, const char* name, const std::string& prefix) {
    if (text_param(edit, name) == "none") return {"noFill", "<" + prefix + "noFill/>"};
    return {"solidFill", solid_fill(prefix, color_param(edit, name))};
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
        xml = with_child(xml, kShapeOrder, fill_kinds(), paint.kind, paint.xml);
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
        xml = with_child(xml, kShapeOrder, {"ln"}, "ln", line);
    }
    write_node(package, target.slide, properties, std::move(xml));
}

std::string format(PptxPackage& package, const json& edit) {
    const auto style = text_format(edit);
    const bool shape_style = has_shape_style(edit);
    if (style.empty() && !shape_style) fail("nothing to change; give bold, size, color, fill or another style");
    const auto target = find_target(edit, package);
    require_plain(target);
    if (!style.empty()) format_text(package, edit, style);
    if (shape_style) format_shape(package, edit);
    return target.where + ": formatted";
}

// ---- 位置 ----

std::string transform_xml(const std::string& prefix, const ShapeRect& rect) {
    return "<" + prefix + "xfrm><" + prefix + "off x=\"" + whole_text(rect.x) + "\" y=\"" + whole_text(rect.y) + "\"/><" +
           prefix + "ext cx=\"" + whole_text(rect.w) + "\" cy=\"" + whole_text(rect.h) + "\"/></" + prefix + "xfrm>";
}

std::string set_position(PptxPackage& package, const json& edit) {
    const auto target = find_target(edit, package);
    require_plain(target);
    const auto& shape = *target.shape;
    if (shape.depth > 0) fail(target.where + " is inside a group; move the group instead");
    if (!shape.rect) fail(target.where + " has no position");
    if (shape.kind == "table" && (present(edit, "width") || present(edit, "height"))) {
        fail(target.where + " is a table; only x and y can be changed");
    }
    if (!present(edit, "x") && !present(edit, "y") && !present(edit, "width") && !present(edit, "height")) {
        fail("give x, y, width or height");
    }
    auto rect = *shape.rect;
    if (present(edit, "x")) rect.x = emu(number_param(edit, "x"));
    if (present(edit, "y")) rect.y = emu(number_param(edit, "y"));
    if (present(edit, "width")) rect.w = emu(number_param(edit, "width"));
    if (present(edit, "height")) rect.h = emu(number_param(edit, "height"));
    if (rect.w < 0 || rect.h < 0) fail("width and height must not be negative");

    const auto& doc = target.slide.doc;
    const auto local = doc.node(shape.node).local;
    const int holder = local == "graphicFrame" ? shape.node
        : doc.child(shape.node, local == "grpSp" ? "grpSpPr" : "spPr");
    if (holder < 0) fail(target.where + " cannot be moved");
    const int transform = doc.child(holder, "xfrm");
    const int offset = transform < 0 ? -1 : doc.child(transform, "off");
    const int extent = transform < 0 ? -1 : doc.child(transform, "ext");
    if (offset < 0 || extent < 0) { // 位置来自版式的占位符,写一份自己的
        const auto& children = doc.node(holder).children;
        const auto prefix = children.empty() ? std::string("a:") : name_prefix(doc.node(children.front()));
        write_node(package, target.slide, holder,
                   with_child(node_xml(doc, holder), kShapeOrder, {"xfrm"}, "xfrm", transform_xml(prefix, rect)));
        return target.where + ": moved";
    }
    // 只改数字,旋转、翻转和组合内部的坐标系都留着。
    write_slide(package, target.slide, {
        set_attribute_edit(doc.node(offset), "x", whole_text(rect.x)),
        set_attribute_edit(doc.node(offset), "y", whole_text(rect.y)),
        set_attribute_edit(doc.node(extent), "cx", whole_text(rect.w)),
        set_attribute_edit(doc.node(extent), "cy", whole_text(rect.h)),
    });
    return target.where + ": moved";
}

// ---- 增删对象 ----

std::set<std::string> attribute_values(const XmlDocument& doc) {
    std::set<std::string> out;
    for (const auto& node : doc.nodes()) {
        for (const auto& attribute : node.attributes) out.insert(xml_unescape(attribute.raw_value));
    }
    return out;
}

std::string delete_shape(PptxPackage& package, const json& edit) {
    const auto target = find_target(edit, package);
    if (target.shape->depth > 0) fail(target.where + " is inside a group; delete the group instead");
    const auto before = reachable_parts(package);
    write_slide(package, target.slide, {remove_node_edit(target.slide.doc.node(target.shape->container))});
    // 只有它用到的图片、图表也去掉:先去掉没人再提到的关系,再去掉走不到的部件。
    const auto raw = package.read(target.slide.part);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) fail("the slide cannot be read after the change");
    const auto used_before = attribute_values(target.slide.doc);
    const auto used_after = attribute_values(*doc);
    std::set<std::string> unused;
    for (const auto& link : package.relationships(target.slide.part)) {
        if (used_before.count(link.id) && !used_after.count(link.id)) unused.insert(link.id);
    }
    remove_relationships(package, target.slide.part, unused);
    const auto after = reachable_parts(package);
    for (const auto& part : before) if (!after.count(part)) remove_part(package, part);
    return target.where + ": deleted";
}

int next_shape_id(const SlideModel& slide) {
    int largest = 1;
    for (const int node : slide.doc.descendants(slide.doc.root(), "cNvPr")) {
        largest = std::max(largest, std::atoi(slide.doc.node(node).value("id").c_str()));
    }
    return largest + 1;
}

// 放到最上层。xml 是一个完整的形状元素;自带命名空间声明,不管这一页用的是什么前缀。
void append_shape(PptxPackage& package, const SlideModel& slide, std::string xml) {
    const int tree = slide.doc.descendant(slide.doc.root(), "spTree");
    const int tail = slide.doc.child(tree, "extLst");
    const auto place = tail < 0 ? slide.doc.node(tree).close_begin : slide.doc.node(tail).begin;
    xml.insert(xml.find('>'), " xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\""
                              " xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\""
                              " xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\"");
    write_slide(package, slide, {{place, place, std::move(xml)}});
}

std::string add_shape(PptxPackage& package, const json& edit) {
    require_transitional(package);
    const auto index = slide_param(edit, package);
    const auto geometry = optional_text(edit, "geometry");
    const bool box = geometry.empty();
    if (!box && std::find(kGeometries.begin(), kGeometries.end(), geometry) == kGeometries.end()) {
        fail("unknown geometry \"" + geometry + "\"");
    }
    const auto text = box ? text_param(edit, "text") : optional_text(edit, "text");
    const ShapeRect rect{emu(number_param(edit, "x")), emu(number_param(edit, "y")),
                         emu(number_param(edit, "width")), emu(number_param(edit, "height"))};
    if (rect.w <= 0 || rect.h <= 0) fail("width and height must be greater than 0");

    const auto slide = open_slide(package, index);
    const int id = next_shape_id(slide);
    const std::string look = box
        ? "<a:noFill/></p:spPr><p:txBody><a:bodyPr wrap=\"square\" rtlCol=\"0\"><a:normAutofit/></a:bodyPr><a:lstStyle/>"
          "<a:p><a:endParaRPr/></a:p></p:txBody>"
        : "<a:solidFill><a:schemeClr val=\"accent1\"/></a:solidFill><a:ln><a:noFill/></a:ln></p:spPr><p:txBody>"
          "<a:bodyPr rtlCol=\"0\" anchor=\"ctr\"/><a:lstStyle/><a:p><a:pPr algn=\"ctr\"/><a:endParaRPr><a:solidFill>"
          "<a:schemeClr val=\"bg1\"/></a:solidFill></a:endParaRPr></a:p></p:txBody>";
    append_shape(package, slide, "<p:sp><p:nvSpPr><p:cNvPr id=\"" + std::to_string(id) + "\" name=\"" +
        (box ? "TextBox " : "Shape ") + std::to_string(id - 1) + "\"/><p:cNvSpPr" + (box ? " txBox=\"1\"" : "") +
        "/><p:nvPr/></p:nvSpPr><p:spPr>" + transform_xml("a:", rect) + "<a:prstGeom prst=\"" + (box ? "rect" : geometry) +
        "\"><a:avLst/></a:prstGeom>" + look + "</p:sp>");

    json step = edit;
    step["shape"] = id;
    step.erase("match");
    if (!text.empty()) set_text(package, step);
    if (const auto style = text_format(edit); !style.empty()) format_text(package, step, style);
    if (has_shape_style(edit)) format_shape(package, step);
    return "slide " + std::to_string(index + 1) + ": added shape " + std::to_string(id);
}

struct PictureType {
    const char* extension;
    const char* content_type;
    double width;
    double height;
};

// 从文件头认图片格式和像素尺寸。只收 PowerPoint 各版本都能显示的三种。
std::optional<PictureType> picture_type(const std::string& bytes) {
    const auto at = [&bytes](std::size_t i) { return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])); };
    const auto pair = [&at](std::size_t high, std::size_t low) { return static_cast<double>(at(high) << 8 | at(low)); };
    if (bytes.size() > 24 && bytes.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0) {
        return PictureType{"png", "image/png", pair(16, 17) * 65536 + pair(18, 19), pair(20, 21) * 65536 + pair(22, 23)};
    }
    if (bytes.size() > 10 && (bytes.compare(0, 6, "GIF87a") == 0 || bytes.compare(0, 6, "GIF89a") == 0)) {
        return PictureType{"gif", "image/gif", pair(7, 6), pair(9, 8)};
    }
    if (bytes.size() < 4 || at(0) != 0xFF || at(1) != 0xD8) return std::nullopt;
    for (std::size_t i = 2; i + 9 < bytes.size();) {
        if (at(i) != 0xFF) return std::nullopt;
        const auto marker = at(i + 1);
        if (marker == 0xFF) {
            ++i;
            continue;
        }
        const bool frame = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
        if (frame) return PictureType{"jpeg", "image/jpeg", pair(i + 7, i + 8), pair(i + 5, i + 6)};
        i += 2 + static_cast<std::size_t>(at(i + 2) << 8 | at(i + 3));
    }
    return std::nullopt;
}

std::string add_picture(PptxPackage& package, const json& edit, const DeckEditOptions& options) {
    require_transitional(package);
    const auto index = slide_param(edit, package);
    const auto path = text_param(edit, "image");
    std::string error = "pictures cannot be read here";
    const auto bytes = options.read_image ? options.read_image(path, error) : std::nullopt;
    if (!bytes) fail(error);
    const auto type = picture_type(*bytes);
    if (!type || type->width <= 0 || type->height <= 0) fail(path + " is not a PNG, JPEG or GIF picture");
    // 只给一边时按原图比例算另一边。
    const double ratio = type->height / type->width;
    const double width = present(edit, "width") ? number_param(edit, "width")
        : present(edit, "height") ? number_param(edit, "height") / ratio : type->width;
    const double height = present(edit, "height") ? number_param(edit, "height") : width * ratio;
    if (width <= 0 || height <= 0) fail("width and height must be greater than 0");
    const ShapeRect rect{emu(number_param(edit, "x")), emu(number_param(edit, "y")), emu(width), emu(height)};

    const auto media = next_part_name(package, std::string("ppt/media/image1.") + type->extension);
    package.write(media, *bytes);
    add_extension_type(package, type->extension, type->content_type);
    const auto link = add_relationship(package, package.slides()[index],
        "http://schemas.openxmlformats.org/officeDocument/2006/relationships/image", media);
    const auto slide = open_slide(package, index);
    const int id = next_shape_id(slide);
    append_shape(package, slide, "<p:pic><p:nvPicPr><p:cNvPr id=\"" + std::to_string(id) + "\" name=\"Picture " +
        std::to_string(id - 1) + "\"/><p:cNvPicPr><a:picLocks noChangeAspect=\"1\"/></p:cNvPicPr><p:nvPr/></p:nvPicPr>"
        "<p:blipFill><a:blip r:embed=\"" + link + "\"/><a:stretch><a:fillRect/></a:stretch></p:blipFill><p:spPr>" +
        transform_xml("a:", rect) + "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></p:spPr></p:pic>");
    return "slide " + std::to_string(index + 1) + ": added picture, shape " + std::to_string(id);
}

// ---- 页面 ----

std::vector<std::string> texts_param(const json& edit) {
    std::vector<std::string> out;
    if (!present(edit, "texts")) return out;
    if (!edit["texts"].is_array()) fail("texts must be a list of strings");
    for (const auto& item : edit["texts"]) {
        if (!item.is_string()) fail("texts must be a list of strings");
        out.push_back(item.get<std::string>());
    }
    return out;
}

std::string page_edit(PptxPackage& package, const std::string& action, const json& edit, DeckEditResult& result) {
    const auto index = slide_param(edit, package);
    const auto name = "slide " + std::to_string(index + 1);
    const auto following = std::to_string(index + 2);
    std::string error;
    if (action == "set_notes") {
        if (!set_notes(package, index, text_param(edit, "text"), error)) fail(error);
        return name + ": notes set";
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
        result.added.push_back(describe_slide(package, index + 1));
        return name + ": copied to slide " + following;
    }
    require_transitional(package);
    if (!add_slide(package, index, optional_text(edit, "layout"), texts_param(edit), error)) fail(error);
    result.added.push_back(describe_slide(package, index + 1));
    return "added slide " + following;
}

std::string run(PptxPackage& package, const json& edit, const DeckEditOptions& options, DeckEditResult& result) {
    if (!edit.is_object()) fail("each edit must be an object");
    const auto action = text_param(edit, "action");
    if (action == "set_text") return set_text(package, edit);
    if (action == "replace_text") return replace_text(package, edit);
    if (action == "format") return format(package, edit);
    if (action == "set_position") return set_position(package, edit);
    if (action == "add_shape") return add_shape(package, edit);
    if (action == "add_picture") return add_picture(package, edit, options);
    if (action == "delete_shape") return delete_shape(package, edit);
    if (action == "set_notes" || action == "add_slide" || action == "duplicate_slide" || action == "delete_slide" ||
        action == "move_slide") {
        return page_edit(package, action, edit, result);
    }
    fail("unknown action \"" + action + "\"");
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
    result.ok = true;
    return result;
}

json deck_edit_schema() {
    const auto field = [](const char* type, const char* description) {
        return json{{"type", type}, {"description", description}};
    };
    const auto plain = [](const char* type) { return json{{"type", type}}; };
    json properties = json::object();
    properties["action"] = plain("string");
    properties["action"]["enum"] = json::array({"set_text", "replace_text", "format", "set_position", "add_shape",
        "add_picture", "delete_shape", "set_notes", "add_slide", "duplicate_slide", "delete_slide", "move_slide"});
    properties["slide"] = field("integer", "Slide number from 1. replace_text covers the whole deck without it; "
                                           "add_slide inserts after it.");
    properties["shape"] = field("integer", "Shape id, for set_text, format, set_position and delete_shape.");
    properties["row"] = field("integer", "Table row from 1.");
    properties["column"] = field("integer", "Table column from 1.");
    properties["text"] = field("string", "set_text, set_notes, add_shape: the full text, one paragraph per line, leading "
                                         "tabs for the outline level. Unchanged text keeps its formatting.");
    properties["find"] = field("string", "replace_text: text within one paragraph.");
    properties["replace"] = plain("string");
    properties["match"] = field("string", "format: style only this text, not everything in the shape.");
    properties["bold"] = plain("boolean");
    properties["italic"] = plain("boolean");
    properties["underline"] = plain("boolean");
    properties["size"] = field("number", "Font size in points.");
    properties["color"] = field("string", "Text color #RRGGBB.");
    properties["font"] = plain("string");
    properties["align"] = plain("string");
    properties["align"]["enum"] = json::array({"left", "center", "right", "justify"});
    properties["fill"] = field("string", "Shape fill #RRGGBB or none.");
    properties["outline"] = field("string", "Outline color #RRGGBB or none.");
    properties["outline_width"] = field("number", "Points.");
    properties["x"] = field("number", "x, y, width and height are pixels.");
    properties["y"] = plain("number");
    properties["width"] = plain("number");
    properties["height"] = plain("number");
    properties["geometry"] = field("string", "add_shape: leave out for a plain text box.");
    properties["geometry"]["enum"] = json::array();
    for (const auto* name : kGeometries) properties["geometry"]["enum"].push_back(name);
    properties["image"] = field("string", "add_picture: path of a PNG, JPEG or GIF file.");
    properties["layout"] = field("string", "add_slide: layout name; the previous slide's layout by default.");
    properties["texts"] = field("array", "add_slide: text for the placeholders in order, title first.");
    properties["texts"]["items"] = plain("string");
    properties["to"] = field("integer", "move_slide: the new slide number.");

    json item = plain("object");
    item["properties"] = std::move(properties);
    item["required"] = json::array({"action"});
    json schema = plain("array");
    schema["minItems"] = 1;
    schema["items"] = std::move(item);
    return schema;
}

} // namespace acecode::slides
