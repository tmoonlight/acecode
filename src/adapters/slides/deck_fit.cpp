#include "deck_fit.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <vector>

namespace acecode::slides {
namespace {

constexpr double kEmuPerPoint = 12700;
constexpr double kDefaultSize = 18;
constexpr double kLineHeight = 1.2;
constexpr double kParagraphGap = 0.35;
// 估算有误差,超出这么多才提醒。
constexpr double kTolerance = 1.15;

// 一个字占几个字宽。中日韩和全角符号一个字宽,英文按常见无衬线体的平均宽度。
double advance(std::uint32_t c) {
    if (c >= 0x2E80) return 1;
    if (c == ' ' || c == 'i' || c == 'l' || c == 'j' || c == '.' || c == ',' || c == '\'') return 0.27;
    if (c >= 'A' && c <= 'Z') return 0.67;
    if (c == 'm' || c == 'w') return 0.78;
    return 0.53;
}

double text_width(const std::string& text) {
    double out = 0;
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        const std::size_t length = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
        std::uint32_t c = lead < 0x80 ? lead : lead & (0x7F >> length);
        for (std::size_t k = 1; k < length && i + k < text.size(); ++k) c = c << 6 | (static_cast<unsigned char>(text[i + k]) & 0x3F);
        out += advance(c);
        i += length;
    }
    return out;
}

// 列表样式里某一级的字号,没写返回 0。
double style_size(const XmlDocument& doc, int style, int level) {
    if (style < 0) return 0;
    const int properties = doc.child(style, "lvl" + std::to_string(level + 1) + "pPr");
    const int defaults = properties < 0 ? -1 : doc.child(properties, "defRPr");
    return defaults < 0 ? 0 : std::strtod(doc.node(defaults).value("sz").c_str(), nullptr) / 100;
}

std::string family_of(const std::string& type) {
    if (type == "title" || type == "ctrTitle") return "title";
    if (type == "body" || type == "content" || type == "obj" || type == "subTitle") return "body";
    return "other";
}

// 占位符沿用的字号:版式里的同一个占位符,再到母版的同类占位符和母版文字样式。
double inherited_size(const PptxPackage& package, const SlideModel& slide, const ShapeInfo& shape, int level) {
    if (shape.placeholder.empty()) return kDefaultSize;
    const int holder = slide.doc.descendant(shape.node, "ph");
    const auto index = holder < 0 ? std::string{} : slide.doc.node(holder).value("idx");
    const auto family = family_of(shape.placeholder);
    if (const auto layout = slide.layout_part.empty() ? std::nullopt : load_slide(package, slide.layout_part)) {
        for (const auto& item : layout->shapes) {
            if (item.placeholder.empty() || item.text_body < 0) continue;
            const int other = layout->doc.descendant(item.node, "ph");
            const auto other_index = other < 0 ? std::string{} : layout->doc.node(other).value("idx");
            if (index.empty() ? family_of(item.placeholder) != family || !other_index.empty() : other_index != index) continue;
            if (const auto size = style_size(layout->doc, layout->doc.child(item.text_body, "lstStyle"), level); size > 0) return size;
            break;
        }
    }
    const auto master = related_part(package, slide.layout_part, "/slideMaster");
    const auto raw = master.empty() ? std::nullopt : package.read(master);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) return kDefaultSize;
    const int styles = doc->child(doc->root(), "txStyles");
    const auto size = styles < 0 ? 0 : style_size(*doc, doc->child(styles, family + "Style"), level);
    return size > 0 ? size : kDefaultSize;
}

// 预设形状的文字只排在形状里的一块(PowerPoint 的形状定义里各自写着,这里取默认调整值下的大小):
// 椭圆是内接的那一块,菱形、三角形只有一半高宽,箭头只有箭杆那一半高。其余形状按整个框算,宁可少报。
// 回归:以前一律按外框算,52 px 的圆里写「01」、96 px 的圆里写「星图」在 PowerPoint 里都折成两行,却没有提醒
// (2026-12-11 真实模型做的 PPT)。
struct TextArea {
    double width = 1;   // 占外框宽高的比例
    double height = 1;
    double corner = 0;  // 圆角矩形每边再让出短边的这个比例
};

TextArea text_area(const XmlDocument& doc, int node) {
    const int geometry = doc.child(doc.child(node, "spPr"), "prstGeom");
    const auto name = geometry < 0 ? std::string{} : doc.node(geometry).value("prst");
    if (name == "ellipse" || name == "flowChartConnector") return {0.7071, 0.7071, 0};
    if (name == "diamond" || name == "flowChartDecision" || name == "triangle") return {0.5, 0.5, 0};
    if (name == "roundRect") return {1, 1, 0.16667 * 0.29289};
    if (name == "rightArrow" || name == "leftArrow") return {1, 0.5, 0};
    if (name == "upArrow" || name == "downArrow") return {0.5, 1, 0};
    return {};
}

double inset(const XmlDocument& doc, int properties, const char* name, double fallback) {
    const auto* attribute = properties < 0 ? nullptr : doc.node(properties).attribute(name);
    return attribute ? std::strtod(std::string(attribute->raw_value).c_str(), nullptr) : fallback;
}

} // namespace

std::string overflow_warning(const PptxPackage& package, const SlideModel& slide, const ShapeInfo& shape) {
    if (shape.text_body < 0 || !shape.rect || shape.rect->w <= 0 || shape.rect->h <= 0) return {};
    const auto& doc = slide.doc;
    const int properties = doc.child(shape.text_body, "bodyPr");
    if (properties >= 0) {
        const auto vertical = doc.node(properties).value("vert");
        if (doc.node(properties).value("wrap") == "none" || (!vertical.empty() && vertical != "horz")) return {};
    }
    const auto area = text_area(doc, shape.node);
    const double corner = 2 * area.corner * std::min(shape.rect->w, shape.rect->h);
    const double width = (shape.rect->w * area.width - corner - inset(doc, properties, "lIns", 91440) -
                          inset(doc, properties, "rIns", 91440)) / kEmuPerPoint;
    const double height = (shape.rect->h * area.height - corner - inset(doc, properties, "tIns", 45720) -
                           inset(doc, properties, "bIns", 45720)) / kEmuPerPoint;
    if (width <= 0 || height <= 0) return {};
    const int own_style = doc.child(shape.text_body, "lstStyle");
    double needed = 0;
    bool first = true;
    for (const int paragraph : doc.children(shape.text_body, "p")) {
        const int style = doc.child(paragraph, "pPr");
        const int level = style < 0 ? 0 : std::clamp(std::atoi(doc.node(style).value("lvl").c_str()), 0, 8);
        double base = style_size(doc, own_style, level);
        if (base <= 0) base = inherited_size(package, slide, shape, level);
        double size = 0;
        double line = 0;
        double lines = 1;
        const double room = std::max(width - level * 20.0, width * 0.3);
        for (const int item : doc.node(paragraph).children) {
            const auto local = doc.node(item).local;
            if (local == "br") {
                ++lines;
                line = 0;
                continue;
            }
            if (local != "r" && local != "fld") continue;
            const int run = doc.child(item, "rPr");
            const auto own = run < 0 ? 0 : std::strtod(doc.node(run).value("sz").c_str(), nullptr) / 100;
            const double current = own > 0 ? own : base;
            size = std::max(size, current);
            const int text = doc.child(item, "t");
            if (text >= 0) line += text_width(doc.text_of(text)) * current;
            if (line > room) {
                lines += std::floor(line / room);
                line = std::fmod(line, room);
            }
        }
        if (size <= 0) size = base;
        needed += lines * size * kLineHeight + (first ? 0 : size * kParagraphGap);
        first = false;
    }
    if (needed <= height * kTolerance) return {};
    const auto pixels = [](double points) { return std::to_string(std::lround(points * 4 / 3)); };
    const bool inner = area.width < 1 || area.height < 1 || area.corner > 0;
    return "shape " + std::to_string(shape.id) + " \"" + shape.name + "\" probably overflows: the text needs about " + pixels(needed) +
           " px of height, the " + (inner ? "text area inside this shape" : "box") + " has " + pixels(height);
}

} // namespace acecode::slides
