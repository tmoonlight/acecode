#include "deck_model.hpp"

#include "deck_text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>

namespace acecode::slides {
namespace {

constexpr std::size_t kMaxChartPoints = 24;
constexpr std::size_t kMaxCellBytes = 400;

bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

double number(const XmlNode& node, std::string_view name) { return std::strtod(node.value(name).c_str(), nullptr); }

struct Frame {
    ShapeRect rect;
    std::optional<ShapeRect> inner; // 组合内部的坐标系
    double rotation = 0;
    bool flipped = false;
};

std::optional<Frame> read_frame(const XmlDocument& doc, int transform) {
    const int offset = transform < 0 ? -1 : doc.child(transform, "off");
    const int extent = transform < 0 ? -1 : doc.child(transform, "ext");
    if (offset < 0 || extent < 0) return std::nullopt;
    Frame out;
    out.rect = {number(doc.node(offset), "x"), number(doc.node(offset), "y"),
                number(doc.node(extent), "cx"), number(doc.node(extent), "cy")};
    out.rotation = std::fmod(number(doc.node(transform), "rot") / 60000.0 + 360.0, 360.0);
    out.flipped = doc.node(transform).value("flipH") == "1" || doc.node(transform).value("flipV") == "1";
    const int child_offset = doc.child(transform, "chOff");
    const int child_extent = doc.child(transform, "chExt");
    if (child_offset >= 0 && child_extent >= 0) {
        out.inner = ShapeRect{number(doc.node(child_offset), "x"), number(doc.node(child_offset), "y"),
                              number(doc.node(child_extent), "cx"), number(doc.node(child_extent), "cy")};
    }
    return out;
}

int non_visual(const XmlDocument& doc, int shape) {
    for (const int child : doc.node(shape).children) {
        const auto local = doc.node(child).local;
        if (local.size() > 4 && local.substr(0, 2) == "nv" && local.substr(local.size() - 2) == "Pr") return child;
    }
    return -1;
}

int placeholder_node(const XmlDocument& doc, int shape) {
    const int wrapper = non_visual(doc, shape);
    const int properties = wrapper < 0 ? -1 : doc.child(wrapper, "nvPr");
    return properties < 0 ? -1 : doc.child(properties, "ph");
}

// 同一类占位符在母版里只有一个:正文类都归 body,标题类都归 title。
std::string master_kind(const std::string& type) {
    if (type == "ctrTitle" || type == "title") return "title";
    if (type == "dt" || type == "ftr" || type == "sldNum") return type;
    return "body";
}

// 占位符没写位置时,先找版式里编号相同的,再找母版里同类的。
std::optional<Frame> inherited_frame(const PptxPackage& package, const std::string& layout, const XmlNode& wanted) {
    const auto type = wanted.value("type");
    const auto index = wanted.value("idx");
    const auto search = [&package](const std::string& part, const auto& accepts) -> std::optional<Frame> {
        const auto raw = part.empty() ? std::nullopt : package.read(part);
        const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
        if (!doc) return std::nullopt;
        for (const int holder : doc->descendants(doc->root(), "ph")) {
            if (!accepts(doc->node(holder))) continue;
            const int shape = doc->node(doc->node(doc->node(holder).parent).parent).parent;
            if (auto frame = read_frame(*doc, transform_node(*doc, shape))) return frame;
        }
        return std::nullopt;
    };
    if (auto found = search(layout, [&type, &index](const XmlNode& node) {
            if (!index.empty() || node.attribute("idx")) return node.value("idx") == index;
            return master_kind(node.value("type")) == master_kind(type);
        })) return found;
    return search(related_part(package, layout, "/slideMaster"),
        [&type](const XmlNode& node) { return master_kind(node.value("type")) == master_kind(type); });
}

std::string kind_of(const XmlDocument& doc, int shape, int text_body) {
    const auto& node = doc.node(shape);
    if (node.local == "grpSp") return "group";
    if (node.local == "cxnSp") return "line";
    if (node.local == "pic") {
        for (const auto media : {"videoFile", "audioFile", "wavAudioFile", "quickTimeFile"}) {
            if (doc.descendant(non_visual(doc, shape), media) >= 0) return "media";
        }
        return "picture";
    }
    if (node.local == "graphicFrame") {
        const int data = doc.descendant(shape, "graphicData");
        const auto uri = data < 0 ? std::string{} : doc.node(data).value("uri");
        if (ends_with(uri, "/table")) return "table";
        if (ends_with(uri, "/chart") || ends_with(uri, "/chartex")) return "chart";
        if (ends_with(uri, "/diagram")) return "smartart";
        return "object";
    }
    if (node.local != "sp") return "object";
    const int wrapper = non_visual(doc, shape);
    const int own = wrapper < 0 ? -1 : doc.child(wrapper, "cNvSpPr");
    if (own >= 0 && doc.node(own).value("txBox") == "1") return "text";
    return text_body >= 0 && placeholder_node(doc, shape) >= 0 ? "text" : "shape";
}

bool is_shape(std::string_view local) {
    return local == "sp" || local == "pic" || local == "cxnSp" || local == "graphicFrame" || local == "grpSp" ||
           local == "contentPart";
}

struct Mapping { // 组合内部坐标 → 页面坐标
    double x = 0, y = 0, sx = 1, sy = 1;
    ShapeRect apply(const ShapeRect& r) const { return {x + r.x * sx, y + r.y * sy, r.w * sx, r.h * sy}; }
};

void collect(const PptxPackage& package, SlideModel& model, int parent, int depth, const Mapping& mapping,
             int container, int group) {
    const auto& doc = model.doc;
    for (const int child : doc.node(parent).children) {
        const auto local = doc.node(child).local;
        if (local == "AlternateContent") {
            if (const int choice = doc.child(child, "Choice"); choice >= 0) {
                collect(package, model, choice, depth, mapping, container >= 0 ? container : child, group);
            }
            continue;
        }
        if (!is_shape(local)) continue;
        ShapeInfo info;
        info.node = child;
        info.container = container >= 0 ? container : child;
        info.alternate = container >= 0;
        info.depth = depth;
        info.parent = group;
        info.origin_x = mapping.x;
        info.origin_y = mapping.y;
        info.scale_x = mapping.sx;
        info.scale_y = mapping.sy;
        if (const int wrapper = non_visual(doc, child); wrapper >= 0) {
            if (const int names = doc.child(wrapper, "cNvPr"); names >= 0) {
                info.id = std::atoi(doc.node(names).value("id").c_str());
                info.name = doc.node(names).value("name");
            }
        }
        info.text_body = local == "sp" ? doc.child(child, "txBody") : -1;
        info.kind = kind_of(doc, child, info.text_body);
        if (info.kind == "table") info.table = doc.descendant(child, "tbl");
        const int holder = placeholder_node(doc, child);
        if (holder >= 0) {
            info.placeholder = doc.node(holder).value("type");
            if (info.placeholder.empty()) info.placeholder = "content";
        }
        auto frame = read_frame(doc, transform_node(doc, child));
        if (!frame && holder >= 0) frame = inherited_frame(package, model.layout_part, doc.node(holder));
        Mapping next = mapping;
        if (frame) {
            info.rect = mapping.apply(frame->rect);
            info.rotation = frame->rotation;
            info.flipped = frame->flipped;
            if (frame->inner) {
                next.sx = mapping.sx * (frame->inner->w > 0 ? frame->rect.w / frame->inner->w : 1);
                next.sy = mapping.sy * (frame->inner->h > 0 ? frame->rect.h / frame->inner->h : 1);
                next.x = info.rect->x - frame->inner->x * next.sx;
                next.y = info.rect->y - frame->inner->y * next.sy;
            }
        }
        model.shapes.push_back(std::move(info));
        if (local == "grpSp") collect(package, model, child, depth + 1, next, container, static_cast<int>(model.shapes.size()) - 1);
    }
}

std::string one_line(std::string text, std::size_t limit = std::string::npos) {
    for (auto& c : text) if (c == '\n' || c == '\r' || c == '\t' || c == '\v') c = ' ';
    if (text.size() > limit) {
        auto cut = limit;
        while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
        text = text.substr(0, cut) + "...";
    }
    return text;
}

void append_indented(std::string& out, const std::string& text, const std::string& indent) {
    std::size_t at = 0;
    while (at <= text.size()) {
        const auto stop = std::min(text.find('\n', at), text.size());
        out += indent + "| ";
        for (const char c : text.substr(at, stop - at)) {
            if (c == '\v') out += "\\u000b";
            else out += c;
        }
        out += '\n';
        if (stop == text.size()) break;
        at = stop + 1;
    }
}

// 图表缓存里的一列值。
std::vector<std::string> cached_values(const XmlDocument& doc, int holder) {
    std::vector<std::string> out;
    if (holder < 0) return out;
    for (const int point : doc.descendants(holder, "pt")) {
        const int value = doc.child(point, "v");
        out.push_back(value < 0 ? std::string{} : one_line(doc.text_of(value), kMaxCellBytes));
    }
    return out;
}

std::string joined(const std::vector<std::string>& values) {
    std::string out;
    for (std::size_t i = 0; i < values.size() && i < kMaxChartPoints; ++i) out += (i ? " | " : "") + values[i];
    if (values.size() > kMaxChartPoints) out += " | ... (" + std::to_string(values.size()) + " in total)";
    return out;
}

void describe_chart(const PptxPackage& package, const SlideModel& slide, const ShapeInfo& shape,
                    const std::string& indent, std::string& out) {
    std::string target;
    for (const int chart : slide.doc.descendants(shape.node, "chart")) {
        for (const auto& attribute : slide.doc.node(chart).attributes) {
            if (!ends_with(attribute.name, ":id")) continue;
            for (const auto& link : package.relationships(slide.part)) {
                if (link.id == xml_unescape(attribute.raw_value) && !link.external) target = link.target;
            }
        }
    }
    const auto raw = target.empty() ? std::nullopt : package.read(target);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) return;
    bool first = true;
    for (const int series : doc->descendants(doc->root(), "ser")) {
        if (first) {
            const auto labels = cached_values(*doc, std::max(doc->child(series, "cat"), doc->child(series, "xVal")));
            if (!labels.empty()) out += indent + "| categories: " + joined(labels) + "\n";
            first = false;
        }
        const auto title = cached_values(*doc, doc->child(series, "tx"));
        out += indent + "| series " + (title.empty() ? std::string("(unnamed)") : title.front()) + ": " +
               joined(cached_values(*doc, std::max(doc->child(series, "val"), doc->child(series, "yVal")))) + "\n";
    }
}

void describe_smartart(const PptxPackage& package, const SlideModel& slide, const ShapeInfo& shape,
                       const std::string& indent, std::string& out) {
    const int ids = slide.doc.descendant(shape.node, "relIds");
    if (ids < 0) return;
    for (const auto& attribute : slide.doc.node(ids).attributes) {
        if (!ends_with(attribute.name, ":dm")) continue;
        for (const auto& link : package.relationships(slide.part)) {
            if (link.id != xml_unescape(attribute.raw_value) || link.external) continue;
            const auto raw = package.read(link.target);
            const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
            if (!doc) return;
            for (const int point : doc->descendants(doc->root(), "pt")) {
                const int body = doc->child(point, "t");
                const auto text = body < 0 ? std::string{} : one_line(body_text(*doc, body));
                if (!text.empty()) out += indent + "| " + text + "\n";
            }
        }
    }
}

void describe_table(const SlideModel& slide, const ShapeInfo& shape, const std::string& indent, std::string& out) {
    int number = 0;
    for (const int row : slide.doc.children(shape.table, "tr")) {
        out += indent + "| row " + std::to_string(++number) + ": ";
        bool first = true;
        for (const int cell : slide.doc.children(row, "tc")) {
            if (!first) out += " | ";
            first = false;
            const int body = slide.doc.child(cell, "txBody");
            if (body >= 0) out += one_line(body_text(slide.doc, body), kMaxCellBytes);
        }
        out += '\n';
    }
}

std::string section_of(const PptxPackage& package, std::size_t index) {
    const auto raw = package.read(package.presentation_part());
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) return {};
    const int list = doc->child(doc->root(), "sldIdLst");
    const auto slides = list < 0 ? std::vector<int>{} : doc->children(list, "sldId");
    if (index >= slides.size()) return {};
    const auto wanted = doc->node(slides[index]).value("id");
    for (const int section : doc->descendants(doc->root(), "section")) {
        for (const int entry : doc->descendants(section, "sldId")) {
            if (doc->node(entry).value("id") == wanted) return doc->node(section).value("name");
        }
    }
    return {};
}

std::string layout_name(const PptxPackage& package, const std::string& part) {
    const auto raw = part.empty() ? std::nullopt : package.read(part);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    const int content = doc ? doc->child(doc->root(), "cSld") : -1;
    return content < 0 ? std::string{} : doc->node(content).value("name");
}

} // namespace

const ShapeInfo* SlideModel::find(int id) const {
    for (const auto& shape : shapes) if (shape.id == id) return &shape;
    return nullptr;
}

int transform_node(const XmlDocument& doc, int shape) {
    const auto local = doc.node(shape).local;
    if (local == "graphicFrame") return doc.child(shape, "xfrm");
    const int properties = doc.child(shape, local == "grpSp" ? "grpSpPr" : "spPr");
    return properties < 0 ? -1 : doc.child(properties, "xfrm");
}

std::string related_part(const PptxPackage& package, const std::string& part, std::string_view suffix) {
    if (part.empty()) return {};
    for (const auto& link : package.relationships(part)) {
        if (!link.external && ends_with(link.type, suffix) && package.has(link.target)) return link.target;
    }
    return {};
}

std::optional<SlideModel> load_slide(const PptxPackage& package, const std::string& part) {
    const auto raw = package.read(part);
    auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) return std::nullopt;
    SlideModel model{part, related_part(package, part, "/slideLayout"), std::move(*doc), {}};
    const int tree = model.doc.descendant(model.doc.root(), "spTree");
    if (tree < 0) return std::nullopt;
    collect(package, model, tree, 0, {}, -1, -1);
    return model;
}

std::vector<LayoutInfo> layouts(const PptxPackage& package) {
    std::vector<LayoutInfo> out;
    for (const auto& master : package.listed(package.presentation_part(), "sldMasterIdLst", "sldMasterId")) {
        for (const auto& part : package.listed(master, "sldLayoutIdLst", "sldLayoutId")) {
            if (package.has(part)) out.push_back({part, layout_name(package, part)});
        }
    }
    return out;
}

std::vector<LayoutPreview> layout_previews(const PptxPackage& package) {
    std::vector<LayoutPreview> out;
    for (const auto& layout : layouts(package)) {
        LayoutPreview preview{layout.part, layout.name, {}};
        const auto raw = package.read(layout.part);
        const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
        for (const int holder : doc ? doc->descendants(doc->root(), "ph") : std::vector<int>{}) {
            const auto& node = doc->node(holder);
            auto type = node.value("type");
            if (type == "dt" || type == "ftr" || type == "sldNum" || type == "hdr") continue;
            const int shape = doc->node(doc->node(node.parent).parent).parent;
            auto frame = read_frame(*doc, transform_node(*doc, shape));
            if (!frame) frame = inherited_frame(package, layout.part, node);
            if (frame && frame->rect.w > 0 && frame->rect.h > 0) preview.boxes.push_back({type.empty() ? "content" : type, frame->rect});
        }
        out.push_back(std::move(preview));
    }
    return out;
}

std::string notes_text(const PptxPackage& package, const std::string& slide_part) {
    const auto part = related_part(package, slide_part, "/notesSlide");
    const auto notes = part.empty() ? std::nullopt : load_slide(package, part);
    if (!notes) return {};
    for (const auto& shape : notes->shapes) {
        if (shape.placeholder == "body" && shape.text_body >= 0) return body_text(notes->doc, shape.text_body);
    }
    return {};
}

int table_cell(const XmlDocument& doc, int table, int row, int column) {
    const auto rows = doc.children(table, "tr");
    if (row < 1 || static_cast<std::size_t>(row) > rows.size()) return -1;
    const auto cells = doc.children(rows[static_cast<std::size_t>(row) - 1], "tc");
    if (column < 1 || static_cast<std::size_t>(column) > cells.size()) return -1;
    return cells[static_cast<std::size_t>(column) - 1];
}

std::string describe_slide(const PptxPackage& package, std::size_t index) {
    const auto parts = package.slides();
    std::string out = "Slide " + std::to_string(index + 1);
    const auto slide = index < parts.size() ? load_slide(package, parts[index]) : std::nullopt;
    if (!slide) return out + " (unreadable)\n";
    const auto layout = layout_name(package, slide->layout_part);
    const auto section = section_of(package, index);
    std::string about;
    if (!layout.empty()) about += "layout \"" + one_line(layout) + "\"";
    if (!section.empty()) about += (about.empty() ? "" : ", ") + ("section \"" + one_line(section) + "\"");
    if (slide->doc.node(slide->doc.root()).value("show") == "0") about += about.empty() ? "hidden" : ", hidden";
    out += (about.empty() ? "" : " (" + about + ")") + "\n";
    for (const auto& shape : slide->shapes) {
        const std::string indent(static_cast<std::size_t>(shape.depth) * 2, ' ');
        out += indent + "- shape " + std::to_string(shape.id) + " \"" + one_line(shape.name) + "\" " + shape.kind;
        if (!shape.placeholder.empty()) out += " (" + shape.placeholder + " placeholder)";
        if (shape.rect) {
            const auto px = [](double emu) { return std::to_string(std::lround(emu / kEmuPerPixel)); };
            out += " [" + px(shape.rect->x) + ", " + px(shape.rect->y) + ", " + px(shape.rect->w) + ", " +
                   px(shape.rect->h) + "]";
        }
        if (shape.rotation != 0) out += " rotated " + std::to_string(std::lround(shape.rotation)) + " degrees";
        out += '\n';
        const auto inner = indent + "    ";
        if (shape.table >= 0) describe_table(*slide, shape, inner, out);
        else if (shape.kind == "chart") describe_chart(package, *slide, shape, inner, out);
        else if (shape.kind == "smartart") describe_smartart(package, *slide, shape, inner, out);
        else if (shape.text_body >= 0) {
            const auto text = body_text(slide->doc, shape.text_body);
            if (!text.empty()) append_indented(out, text, inner);
        }
    }
    if (const auto notes = notes_text(package, slide->part); !notes.empty()) {
        out += "  notes:\n";
        append_indented(out, notes, "    ");
    }
    return out;
}

std::string describe_deck(const PptxPackage& package, const std::vector<std::size_t>& pages, std::size_t max_bytes) {
    const auto count = package.slides().size();
    std::string out = std::to_string(count) + (count == 1 ? " slide" : " slides");
    const auto raw = package.read(package.presentation_part());
    if (const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt) {
        if (const int size = doc->child(doc->root(), "sldSz"); size >= 0) {
            out += ", " + std::to_string(std::lround(number(doc->node(size), "cx") / kEmuPerPixel)) + " x " +
                   std::to_string(std::lround(number(doc->node(size), "cy") / kEmuPerPixel)) + " px";
        }
    }
    out += "\nLayouts: ";
    bool first = true;
    for (const auto& layout : layouts(package)) {
        out += (first ? "\"" : ", \"") + one_line(layout.name) + "\"";
        first = false;
    }
    out += "\n";
    std::vector<std::size_t> wanted = pages;
    if (wanted.empty()) for (std::size_t i = 0; i < count; ++i) wanted.push_back(i);
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        if (i > 0 && out.size() > max_bytes) {
            out += "\nStopped here because the output is long. Not shown: slides ";
            for (std::size_t k = i; k < wanted.size(); ++k) out += (k > i ? "," : "") + std::to_string(wanted[k] + 1);
            return out + ".\n";
        }
        out += "\n" + describe_slide(package, wanted[i]);
    }
    return out;
}

} // namespace acecode::slides
