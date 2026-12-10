#include "edit_common.hpp"

#include "deck_pages.hpp"
#include "package_parts.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace acecode::slides::edit {
namespace {

constexpr double kMaxNumber = 100000;

std::set<std::string> attribute_values(const XmlDocument& doc) {
    std::set<std::string> out;
    for (const auto& node : doc.nodes()) {
        for (const auto& attribute : node.attributes) out.insert(xml_unescape(attribute.raw_value));
    }
    return out;
}

} // namespace

void fail(std::string message) { throw EditError{std::move(message)}; }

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

double number_or(const json& edit, const char* name, double fallback) {
    return present(edit, name) ? number_param(edit, name) : fallback;
}

int whole_param(const json& edit, const char* name) {
    if (!present(edit, name)) fail(std::string(name) + " is required");
    if (!edit[name].is_number()) fail(std::string(name) + " must be a whole number");
    const auto value = edit[name].get<double>(); // 形状编号可能很大,不受像素范围限制
    if (value != std::floor(value) || std::abs(value) > 2147483647.0) fail(std::string(name) + " must be a whole number");
    return static_cast<int>(value);
}

std::size_t slide_param(const json& edit, const PptxPackage& package, const char* name) {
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

std::vector<std::string> texts_param(const json& edit, const char* name) {
    std::vector<std::string> out;
    if (!present(edit, name)) return out;
    if (!edit[name].is_array()) fail(std::string(name) + " must be a list");
    for (const auto& item : edit[name]) {
        if (item.is_string()) out.push_back(item.get<std::string>());
        else if (item.is_number()) out.push_back(item.dump());
        else if (item.is_null()) out.emplace_back();
        else fail(std::string(name) + " must be a list of texts");
    }
    return out;
}

// ---- 找对象、写回 ----

double emu(double pixels) { return std::round(pixels * kEmuPerPixel); }
std::string whole_text(double value) { return std::to_string(std::llround(value)); }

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

void require_top_level(const Target& target, const char* instead) {
    if (target.shape->depth > 0) fail(target.where + " is inside a group; " + instead);
}

void require_transitional(const PptxPackage& package) {
    if (!is_transitional(package)) fail("this file uses the strict Open XML variant; new content cannot be added");
}

std::vector<const ShapeInfo*> find_shapes(const json& edit, const SlideModel& slide, std::size_t index) {
    std::vector<int> ids;
    if (present(edit, "shapes")) {
        if (!edit["shapes"].is_array()) fail("shapes must be a list of shape ids");
        for (const auto& item : edit["shapes"]) {
            if (!item.is_number_integer()) fail("shapes must be a list of shape ids");
            ids.push_back(item.get<int>());
        }
    } else {
        ids.push_back(whole_param(edit, "shape"));
    }
    if (ids.empty()) fail("shapes must not be empty");
    std::vector<const ShapeInfo*> out;
    // 按层叠顺序返回,复制和组合之后上下关系不变。
    for (const auto& shape : slide.shapes) {
        if (std::find(ids.begin(), ids.end(), shape.id) != ids.end()) out.push_back(&shape);
    }
    if (out.size() != std::set<int>(ids.begin(), ids.end()).size()) {
        fail("slide " + std::to_string(index + 1) + " does not have all of these shapes");
    }
    return out;
}

void drop_unused_parts(PptxPackage& package, const SlideModel& before_slide, const std::set<std::string>& before) {
    const auto raw = package.read(before_slide.part);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) fail("the slide cannot be read after the change");
    const auto used_before = attribute_values(before_slide.doc);
    const auto used_after = attribute_values(*doc);
    std::set<std::string> unused;
    for (const auto& link : package.relationships(before_slide.part)) {
        if (used_before.count(link.id) && !used_after.count(link.id)) unused.insert(link.id);
    }
    remove_relationships(package, before_slide.part, unused);
    const auto after = reachable_parts(package);
    for (const auto& part : before) if (!after.count(part)) remove_part(package, part);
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

const std::vector<std::string_view>& shape_property_order() {
    static const std::vector<std::string_view> order{
        "xfrm", "custGeom", "prstGeom", "noFill", "solidFill", "gradFill", "blipFill", "pattFill", "grpFill", "ln",
        "effectLst", "effectDag", "scene3d", "sp3d", "extLst"};
    return order;
}

std::string transform_xml(const std::string& prefix, const ShapeRect& rect) {
    return "<" + prefix + "xfrm><" + prefix + "off x=\"" + whole_text(rect.x) + "\" y=\"" + whole_text(rect.y) + "\"/><" +
           prefix + "ext cx=\"" + whole_text(rect.w) + "\" cy=\"" + whole_text(rect.h) + "\"/></" + prefix + "xfrm>";
}

ShapeRect rect_param(const json& edit) {
    const ShapeRect rect{emu(number_param(edit, "x")), emu(number_param(edit, "y")),
                         emu(number_param(edit, "width")), emu(number_param(edit, "height"))};
    if (rect.w <= 0 || rect.h <= 0) fail("width and height must be greater than 0");
    return rect;
}

} // namespace acecode::slides::edit
