#include "deck_paste.hpp"

#include "deck_pages.hpp"
#include "edit_common.hpp"
#include "ooxml/package_parts.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace acecode::slides {
namespace {

using namespace edit;

constexpr const char* kRelations = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
constexpr const char* kPresentationTypes = "application/vnd.openxmlformats-officedocument.presentationml.";
constexpr const char* kFreePlaceholder = "4294967295"; // 占位符「不对应版式」的约定值
constexpr int kDefaultFontSize = 1800;                 // 文本框和形状里没写字号时的大小
constexpr unsigned long long kFirstMasterId = 2147483648ULL;

// 关系类型的最后一段:slideLayout / notesSlide / image …
std::string kind_of(const Relationship& link) { return link.type.substr(link.type.rfind('/') + 1); }

struct Page {
    double w = 0;
    double h = 0;
};

XmlDocument parsed(const Package& package, const std::string& part) {
    const auto raw = package.read(part);
    auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) fail("a part of the file cannot be read");
    return std::move(*doc);
}

std::string changed(const std::string& text, std::vector<XmlEdit> edits) {
    auto next = apply_xml_edits(text, std::move(edits));
    if (!next) fail("the change does not fit the file's structure");
    return declare_prefixes(std::move(*next));
}

Page page_size(const PptxPackage& package) {
    const auto doc = parsed(package, package.presentation_part());
    const int size = doc.child(doc.root(), "sldSz");
    if (size < 0) return {};
    return {std::atof(doc.node(size).value("cx").c_str()), std::atof(doc.node(size).value("cy").c_str())};
}

// 页面坐标的换算:新 = 旧 * scale + shift。
struct Fit {
    double sx = 1, sy = 1, dx = 0, dy = 0;
    bool none() const { return sx == 1 && sy == 1 && dx == 0 && dy == 0; }
};

// 直接写在页面坐标里的 xfrm(组合成员用的是组合自己的坐标,跟着组合走)。
bool on_page(const XmlDocument& doc, int transform) {
    const int holder = doc.node(transform).parent;
    int groups = 0;
    for (int at = doc.ancestor(transform, "grpSp"); at >= 0; at = doc.ancestor(at, "grpSp")) ++groups;
    if (holder >= 0 && doc.node(holder).local == "grpSpPr") return groups == 1; // 0 是整页那一层
    return groups == 0;
}

void fit_positions(const XmlDocument& doc, const Fit& fit, std::vector<XmlEdit>& edits) {
    const auto scaled = [&doc, &edits](int node, const char* name, double scale, double shift) {
        const auto value = std::atof(doc.node(node).value(name).c_str());
        edits.push_back(set_attribute_edit(doc.node(node), name, whole_text(value * scale + shift)));
    };
    for (const int transform : doc.descendants(doc.root(), "xfrm")) {
        const int offset = doc.child(transform, "off");
        const int extent = doc.child(transform, "ext");
        if (offset < 0 || extent < 0 || !on_page(doc, transform)) continue;
        scaled(offset, "x", fit.sx, fit.dx);
        scaled(offset, "y", fit.sy, fit.dy);
        scaled(extent, "cx", fit.sx, 0);
        scaled(extent, "cy", fit.sy, 0);
    }
    for (const int column : doc.descendants(doc.root(), "gridCol")) scaled(column, "w", fit.sx, 0);
    for (const int table : doc.descendants(doc.root(), "tbl")) {
        for (const int row : doc.children(table, "tr")) scaled(row, "h", fit.sy, 0);
    }
}

// 字号跟着对象一起缩放;占位符里没写字号的沿用目标版式的,不动。
void fit_fonts(const XmlDocument& doc, double scale, std::vector<XmlEdit>& edits) {
    const auto size = [scale](double old) { return std::to_string(std::max(100L, std::lround(old * scale / 50) * 50)); };
    for (std::size_t i = 0; i < doc.nodes().size(); ++i) {
        const auto& node = doc.node(static_cast<int>(i));
        const bool style = node.local == "rPr" || node.local == "endParaRPr" || node.local == "defRPr";
        if (style && node.attribute("sz")) {
            edits.push_back(set_attribute_edit(node, "sz", size(std::atof(node.value("sz").c_str()))));
            continue;
        }
        if (node.local != "r" && node.local != "fld") continue;
        const int shape = doc.ancestor(static_cast<int>(i), "sp");
        const int styles = shape < 0 ? -1 : doc.descendant(shape, "lstStyle");
        if (shape >= 0 && (doc.descendant(shape, "ph") >= 0 || (styles >= 0 && doc.descendant(styles, "defRPr") >= 0))) continue;
        const int own = doc.child(static_cast<int>(i), "rPr");
        if (own < 0) {
            edits.push_back({node.open_end, node.open_end, "<" + name_prefix(node) + "rPr sz=\"" + size(kDefaultFontSize) + "\"/>"});
        } else if (!doc.node(own).attribute("sz")) {
            edits.push_back(set_attribute_edit(doc.node(own), "sz", size(kDefaultFontSize)));
        }
    }
}

std::string attribute_or(const XmlNode& node, std::string_view name, const char* fallback) {
    return node.attribute(name) ? node.value(name) : fallback;
}

class Paster {
public:
    Paster(PptxPackage& package, const PptxPackage& source, const SlidePaste& paste)
        : package_(package), source_(source), paste_(paste), base_(package.slides().at(paste.at == 0 ? 0 : paste.at - 1)) {
        const auto from = page_size(source);
        const auto to = page_size(package);
        if (from.w <= 0 || from.h <= 0 || to.w <= 0 || to.h <= 0 || (from.w == to.w && from.h == to.h)) return;
        // 与 PowerPoint 相同:页面上的对象等比缩放、居中;版式和母版按两个方向各自拉伸。
        const double scale = std::min(to.w / from.w, to.h / from.h);
        slide_fit_ = {scale, scale, (to.w - from.w * scale) / 2, (to.h - from.h * scale) / 2};
        design_fit_ = {to.w / from.w, to.h / from.h, 0, 0};
    }

    void run() {
        const auto pages = source_.slides();
        std::map<std::string, std::string> copies; // 原来的页 → 新页
        std::size_t at = paste_.at;
        for (const auto index : paste_.pages) {
            if (index >= pages.size()) fail("there is no slide " + std::to_string(index + 1) + " to paste");
            const auto part = add_page(pages[index]);
            copies.emplace(pages[index], part);
            added_.emplace_back(pages[index], part);
            std::string error;
            if (!insert_slide(package_, at++, part, error)) fail(error);
        }
        for (const auto& [from, to] : added_) relink(from, to, copies);
    }

private:
    // 照抄 from 的关系表,目标换成搬过来的那份。decided 是调用方定好的(关系种类 → 部件,空串表示去掉这条),其余照常搬。
    void bring_relationships(const std::string& from, const std::string& to, const std::map<std::string, std::string>& decided) {
        const auto raw = source_.read(relationships_part(from));
        if (!raw) return;
        package_.write(relationships_part(to), *raw);
        std::map<std::string, std::string> targets;
        std::set<std::string> dropped;
        for (const auto& link : source_.relationships(from)) {
            if (link.external) continue;
            const auto found = decided.find(kind_of(link));
            const auto target = found != decided.end() ? found->second : bring_part(link);
            if (target.empty()) dropped.insert(link.id);
            else targets[link.id] = target;
        }
        retarget_relationships(package_, to, targets);
        remove_relationships(package_, to, dropped);
    }

    // 图片和音视频几页可以共用一份;图表、SmartArt、嵌入对象各要一份自己的。
    std::string bring_part(const Relationship& link) {
        static const std::set<std::string> kShared{"image", "video", "audio", "media", "font"};
        const bool shared = kShared.count(kind_of(link)) > 0;
        if (shared) {
            if (const auto found = shared_.find(link.target); found != shared_.end()) return found->second;
        }
        if (!source_.has(link.target)) return {};
        const auto part = import_part(source_, link.target, package_, shared);
        if (part.empty()) fail("the slide depends on other slides and cannot be copied");
        if (shared) shared_[link.target] = part;
        return part;
    }

    void write_part(const std::string& part, std::string content, const char* type) {
        package_.write(part, std::move(content));
        add_content_type(package_, part, std::string(kPresentationTypes) + type + "+xml");
    }

    // ---- 页面 ----

    std::string add_page(const std::string& from) {
        const auto slide = load_slide(source_, from);
        if (!slide) fail("the slide cannot be read");
        const auto [layout, matched] = layout_for(slide->layout_part);
        std::vector<XmlEdit> edits;
        if (matched) match_placeholders(*slide, layout, edits);
        if (!slide_fit_.none()) {
            fit_positions(slide->doc, slide_fit_, edits);
            fit_fonts(slide->doc, slide_fit_.sx, edits);
        }
        const auto part = next_part_name(package_, "ppt/slides/slide1.xml");
        write_part(part, edits.empty() ? slide->doc.text() : changed(slide->doc.text(), std::move(edits)), "slide");
        const auto notes = related_part(source_, from, "/notesSlide");
        bring_relationships(from, part, {
            {"slideLayout", layout},
            {"comments", ""},
            {"slide", part}, // 全部贴完再改指,见 relink
            {"notesSlide", source_.has(notes) ? add_notes(notes, part) : std::string{}},
        });
        bring_table_styles(slide->doc);
        return part;
    }

    std::string add_notes(const std::string& from, const std::string& slide) {
        std::string error;
        const auto master = ensure_notes_master(package_, error);
        if (master.empty()) fail(error);
        const auto part = next_part_name(package_, "ppt/notesSlides/notesSlide1.xml");
        write_part(part, source_.read(from).value_or(std::string{}), "notesSlide");
        bring_relationships(from, part, {{"notesMaster", master}, {"slide", slide}});
        return part;
    }

    // 跳到某一页的链接:一起贴的指向新页;本份里还在的那一页不变;其余去掉。
    void relink(const std::string& from, const std::string& to, const std::map<std::string, std::string>& copies) {
        std::map<std::string, std::string> targets;
        std::set<std::string> dropped;
        for (const auto& link : source_.relationships(from)) {
            if (link.external || kind_of(link) != "slide") continue;
            if (const auto copy = copies.find(link.target); copy != copies.end()) targets[link.id] = copy->second;
            else if (still_here(link.target)) targets[link.id] = link.target;
            else dropped.insert(link.id);
        }
        if (!targets.empty()) retarget_relationships(package_, to, targets);
        if (!dropped.empty()) drop_links(package_, to, dropped);
    }

    // 页面部件名可能已经让给了别的页,所以连同页面编号一起认。
    bool still_here(const std::string& part) const {
        return paste_.same_deck && !slide_number(source_, part).empty() && slide_number(source_, part) == slide_number(package_, part);
    }

    static std::string slide_number(const PptxPackage& package, const std::string& part) {
        const auto parts = package.slides();
        const auto at = std::find(parts.begin(), parts.end(), part);
        const auto doc = parsed(package, package.presentation_part());
        const int list = doc.child(doc.root(), "sldIdLst");
        const auto entries = list < 0 ? std::vector<int>{} : doc.children(list, "sldId");
        const auto index = static_cast<std::size_t>(at - parts.begin());
        return at == parts.end() || index >= entries.size() ? std::string{} : doc.node(entries[index]).value("id");
    }

    // 按名字换到了目标的版式:编号对不上的占位符改成同类里空着的那个,一个都没有就留在原处、写上自己的位置。
    void match_placeholders(const SlideModel& slide, const std::string& layout_part, std::vector<XmlEdit>& edits) const {
        const auto layout = load_slide(package_, layout_part);
        if (!layout) fail("the layout cannot be read");
        const auto holder_of = [](const SlideModel& model, const ShapeInfo& shape) -> const XmlNode& {
            return model.doc.node(model.doc.descendant(shape.node, "ph"));
        };
        const auto usable = [](const ShapeInfo& shape) {
            return !shape.placeholder.empty() && shape.depth == 0 && !shape.alternate && !is_footer_placeholder(shape.placeholder);
        };
        const auto same_kind = [](const ShapeInfo& a, const ShapeInfo& b) {
            return placeholder_family(a.placeholder) == placeholder_family(b.placeholder);
        };
        std::vector<const ShapeInfo*> free;
        std::vector<const ShapeInfo*> waiting;
        for (const auto& shape : layout->shapes) if (usable(shape)) free.push_back(&shape);
        for (const auto& shape : slide.shapes) {
            if (!usable(shape)) continue;
            const auto idx = attribute_or(holder_of(slide, shape), "idx", "0");
            if (idx == kFreePlaceholder) continue;
            const auto exact = std::find_if(free.begin(), free.end(), [&layout, &holder_of, &same_kind, &shape, &idx](const ShapeInfo* item) {
                return same_kind(*item, shape) && attribute_or(holder_of(*layout, *item), "idx", "0") == idx;
            });
            if (exact == free.end()) waiting.push_back(&shape);
            else free.erase(exact);
        }
        for (const auto* shape : waiting) {
            const auto& holder = holder_of(slide, *shape);
            const auto found = std::find_if(free.begin(), free.end(), [&same_kind, shape](const ShapeInfo* item) { return same_kind(*item, *shape); });
            if (found != free.end()) {
                std::string xml = "<" + std::string(holder.name);
                for (const auto name : {"type", "orient", "sz", "idx"}) {
                    if (const auto* model = holder_of(*layout, **found).attribute(name)) {
                        xml += " " + std::string(name) + "=\"" + std::string(model->raw_value) + "\"";
                    }
                }
                edits.push_back({holder.begin, holder.end, xml + "/>"});
                free.erase(found);
                continue;
            }
            edits.push_back(set_attribute_edit(holder, "idx", kFreePlaceholder));
            const int properties = slide.doc.child(shape->node, "spPr");
            if (properties < 0 || !shape->rect || transform_node(slide.doc, shape->node) >= 0) continue;
            const auto& node = slide.doc.node(properties);
            const auto& fit = slide_fit_;
            const ShapeRect rect{shape->rect->x * fit.sx + fit.dx, shape->rect->y * fit.sy + fit.dy, shape->rect->w * fit.sx, shape->rect->h * fit.sy};
            edits.push_back({node.begin, node.end, with_child(node_xml(slide.doc, properties), shape_property_order(), {"xfrm"}, "xfrm",
                                                              transform_xml("a:", rect))});
        }
    }

    // ---- 版式和母版 ----

    // 搬过来之后的样子;母版里的版式清单去掉,另外登记。
    std::string design_xml(const PptxPackage& package, const std::string& part, bool fit) const {
        const auto doc = parsed(package, part);
        std::vector<XmlEdit> edits;
        if (const int list = doc.child(doc.root(), "sldLayoutIdLst"); list >= 0) edits.push_back(remove_node_edit(doc.node(list)));
        if (fit && !design_fit_.none()) fit_positions(doc, design_fit_, edits);
        return edits.empty() ? doc.text() : changed(doc.text(), std::move(edits));
    }

    // 两份文件里的版式或母版是不是同一个:内容和它用到的主题、图片都相同。
    std::string signature(const PptxPackage& package, const std::string& part, bool fit) const {
        std::map<std::string, std::string> links;
        for (const auto& link : package.relationships(part)) {
            const auto kind = kind_of(link);
            if (kind == "slideLayout" || kind == "slideMaster") continue;
            links[link.id] = kind + '\0' + (link.external ? link.target : package.read(link.target).value_or(std::string{}));
        }
        auto out = design_xml(package, part, fit);
        for (const auto& [id, content] : links) out += '\0' + id + '\0' + content;
        return out;
    }

    static std::vector<std::string> related(const PptxPackage& package, const std::string& part, const char* kind) {
        std::vector<std::string> out;
        for (const auto& link : package.relationships(part)) {
            if (!link.external && kind_of(link) == kind && package.has(link.target)) out.push_back(link.target);
        }
        return out;
    }

    static std::string layout_name(const PptxPackage& package, const std::string& part) {
        const auto doc = parsed(package, part);
        const int content = doc.child(doc.root(), "cSld");
        return content < 0 ? std::string{} : doc.node(content).value("name");
    }

    struct Layout {
        std::string part;
        bool matched = false; // 按名字对上的,占位符未必相同
    };

    Layout layout_for(const std::string& from) {
        if (from.empty()) fail("the slide has no layout");
        if (const auto done = layouts_.find(from); done != layouts_.end()) return done->second;
        const auto from_master = related_part(source_, from, "/slideMaster");
        if (from_master.empty()) fail("the layout has no master");
        std::string master;
        const auto wanted = signature(source_, from_master, true);
        for (const auto& item : related(package_, package_.presentation_part(), "slideMaster")) {
            if (signature(package_, item, false) == wanted) { master = item; break; }
        }
        Layout out;
        if (master.empty() && !paste_.keep_design) { // 用目标的主题:先按名字找版式,没有就把版式带过来
            master = related_part(package_, related_part(package_, base_, "/slideLayout"), "/slideMaster");
            const auto name = layout_name(source_, from);
            for (const auto& item : related(package_, master, "slideLayout")) {
                if (!name.empty() && layout_name(package_, item) == name) { out = {item, true}; break; }
            }
        } else {
            if (master.empty()) master = add_master(from_master);
            const auto same = signature(source_, from, true);
            for (const auto& item : related(package_, master, "slideLayout")) {
                if (signature(package_, item, false) == same) { out.part = item; break; }
            }
        }
        if (out.part.empty()) out.part = add_layout(from, master);
        layouts_[from] = out;
        return out;
    }

    std::string add_layout(const std::string& from, const std::string& master) {
        const auto part = next_part_name(package_, "ppt/slideLayouts/slideLayout1.xml");
        write_part(part, design_xml(source_, from, true), "slideLayout");
        bring_relationships(from, part, {{"slideMaster", master}});
        const auto id = add_relationship(package_, master, std::string(kRelations) + "/slideLayout", part);
        list_design(master, "sldLayoutIdLst", "sldLayoutId", id, "clrMap");
        return part;
    }

    std::string add_master(const std::string& from) {
        const auto part = next_part_name(package_, "ppt/slideMasters/slideMaster1.xml");
        write_part(part, design_xml(source_, from, true), "slideMaster");
        bring_relationships(from, part, {{"slideLayout", ""}}); // 只带用到的版式
        const auto id = add_relationship(package_, package_.presentation_part(), std::string(kRelations) + "/slideMaster", part);
        list_design(package_.presentation_part(), "sldMasterIdLst", "sldMasterId", id, "");
        return part;
    }

    // 在 part 的清单末尾登记一项;没有清单就建在 previous 那个元素后面。
    void list_design(const std::string& part, const char* list, const char* item, const std::string& relation, const char* previous) {
        const auto number = std::to_string(free_design_id());
        const auto doc = parsed(package_, part);
        const int node = doc.child(doc.root(), list);
        const int place = node >= 0 ? node : doc.child(doc.root(), previous);
        if (place < 0) fail("the file has no place to list a layout");
        const auto prefix = name_prefix(doc.node(place));
        const auto link = doc.prefix_for(place, kRelations).value_or("r");
        const auto entry = "<" + prefix + item + " id=\"" + number + "\" " + link + ":id=\"" + relation + "\"/>";
        const auto open = "<" + prefix + list + ">";
        const auto close = "</" + prefix + list + ">";
        const auto& at = doc.node(place);
        XmlEdit edit{at.close_begin, at.close_begin, entry};
        if (node < 0) edit = {at.end, at.end, open + entry + close};
        else if (at.self_closing) edit = {at.begin, at.end, open + entry + close};
        package_.write(part, changed(doc.text(), {std::move(edit)}));
    }

    // 母版和版式的编号在整份文件里不能重复,重了 PowerPoint 会报文件损坏。
    unsigned long long free_design_id() const {
        std::set<std::string> used;
        const auto main = package_.presentation_part();
        auto parts = related(package_, main, "slideMaster");
        parts.push_back(main);
        for (const auto& part : parts) {
            const auto doc = parsed(package_, part);
            for (const auto name : {"sldLayoutId", "sldMasterId"}) {
                for (const int node : doc.descendants(doc.root(), name)) used.insert(doc.node(node).value("id"));
            }
        }
        auto id = kFirstMasterId;
        while (used.count(std::to_string(id))) ++id;
        return id;
    }

    // 表格样式只记编号,定义在另一个部件里;目标没有的带过来。
    void bring_table_styles(const XmlDocument& slide) {
        const auto from = related_part(source_, source_.presentation_part(), "/tableStyles");
        const auto to = related_part(package_, package_.presentation_part(), "/tableStyles");
        if (from.empty() || to.empty()) return;
        for (const int node : slide.descendants(slide.root(), "tableStyleId")) {
            const auto id = slide.text_of(node);
            const auto target = parsed(package_, to);
            const auto find = [&id](const XmlDocument& doc) {
                for (const int item : doc.children(doc.root(), "tblStyle")) if (doc.node(item).value("styleId") == id) return item;
                return -1;
            };
            const auto origin = parsed(source_, from);
            const int style = find(origin);
            if (style < 0 || find(target) >= 0) continue;
            const auto& root = target.node(target.root());
            const auto xml = node_xml(origin, style);
            std::string text = target.text();
            if (root.self_closing) {
                text.replace(text.rfind('/', root.open_end), std::string::npos, ">" + xml + "</" + std::string(root.name) + ">");
            } else {
                text.insert(root.close_begin, xml);
            }
            package_.write(to, declare_prefixes(std::move(text)));
        }
    }

    PptxPackage& package_;
    const PptxPackage& source_;
    const SlidePaste& paste_;
    const std::string base_;
    Fit slide_fit_;
    Fit design_fit_;
    std::map<std::string, std::string> shared_;
    std::map<std::string, Layout> layouts_;
    std::vector<std::pair<std::string, std::string>> added_;
};

} // namespace

bool paste_slides(PptxPackage& package, const PptxPackage& source, const SlidePaste& paste, std::string& error) {
    if (paste.pages.empty() || package.slides().empty() || paste.at > package.slides().size()) {
        error = "there is nothing to paste or no such place";
        return false;
    }
    try {
        require_transitional(source);
        require_transitional(package);
        Paster(package, source, paste).run();
        return true;
    } catch (const EditError& problem) {
        error = problem.message;
        return false;
    }
}

} // namespace acecode::slides
