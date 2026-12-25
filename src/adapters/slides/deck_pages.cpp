#include "deck_pages.hpp"

#include "deck_model.hpp"
#include "deck_text.hpp"
#include "ooxml/package_parts.hpp"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>

namespace acecode::slides {
namespace {

constexpr const char* kRelationTypes = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
constexpr const char* kNamespaces =
    " xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\""
    " xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\""
    " xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\"";
constexpr const char* kXmlHead = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
constexpr const char* kTreeHead =
    "<p:spTree><p:nvGrpSpPr><p:cNvPr id=\"1\" name=\"\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr><a:xfrm>"
    "<a:off x=\"0\" y=\"0\"/><a:ext cx=\"0\" cy=\"0\"/><a:chOff x=\"0\" y=\"0\"/><a:chExt cx=\"0\" cy=\"0\"/></a:xfrm></p:grpSpPr>";
constexpr const char* kEmptyBody = "<p:txBody><a:bodyPr/><a:lstStyle/><a:p><a:endParaRPr/></a:p></p:txBody>";

bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

std::string relation_type(std::string_view name) { return std::string(kRelationTypes) + "/" + std::string(name); }

struct Presentation {
    std::string part;
    XmlDocument doc;
    std::vector<int> slides;                  // sldId 节点
    std::map<std::string, int> section_entry; // 页面编号 → 分节列表里的节点
};

std::optional<Presentation> read_presentation(const PptxPackage& package) {
    const auto part = package.presentation_part();
    const auto raw = package.read(part);
    auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) return std::nullopt;
    Presentation out{part, std::move(*doc), {}, {}};
    const int list = out.doc.child(out.doc.root(), "sldIdLst");
    if (list >= 0) out.slides = out.doc.children(list, "sldId");
    for (const int section : out.doc.descendants(out.doc.root(), "section")) {
        for (const int entry : out.doc.descendants(section, "sldId")) {
            out.section_entry[out.doc.node(entry).value("id")] = entry;
        }
    }
    return out;
}

std::string relation_id(const XmlNode& node) {
    for (const auto& attribute : node.attributes) {
        if (ends_with(attribute.name, ":id")) return xml_unescape(attribute.raw_value);
    }
    return {};
}

bool write_edits(PptxPackage& package, const std::string& part, const std::string& raw, std::vector<XmlEdit> edits,
                 std::string& error) {
    auto next = apply_xml_edits(raw, std::move(edits));
    if (!next) {
        error = "the change does not fit the file's structure";
        return false;
    }
    package.write(part, declare_prefixes(std::move(*next)));
    return true;
}

bool check_index(const Presentation& presentation, std::size_t index, std::string& error) {
    if (index < presentation.slides.size()) return true;
    error = "there is no slide " + std::to_string(index + 1) + "; the deck has " +
            std::to_string(presentation.slides.size());
    return false;
}

} // namespace

bool insert_slide(PptxPackage& package, std::size_t at, const std::string& part, std::string& error) {
    const auto id = add_relationship(package, package.presentation_part(), relation_type("slide"), part);
    const auto presentation = read_presentation(package);
    const auto beside = at == 0 ? 0 : at - 1; // 照着登记的那一页
    if (!presentation || !check_index(*presentation, beside, error)) return false;
    const auto& doc = presentation->doc;
    long long largest = 255;
    for (const int node : presentation->slides) largest = std::max(largest, std::atoll(doc.node(node).value("id").c_str()));
    const auto number = std::to_string(largest + 1);
    const auto& model = doc.node(presentation->slides[beside]);
    auto entry = node_xml(doc, presentation->slides[beside]);
    for (const auto& attribute : model.attributes) {
        if (ends_with(attribute.name, ":id")) entry = with_attribute(entry, attribute.name, id);
    }
    entry = with_attribute(entry, "id", number);
    const auto place = [at](const XmlNode& node) { return at == 0 ? node.begin : node.end; };
    std::vector<XmlEdit> edits{{place(model), place(model), entry}};
    if (const auto found = presentation->section_entry.find(model.value("id")); found != presentation->section_entry.end()) {
        const auto& section = doc.node(found->second);
        edits.push_back({place(section), place(section), with_attribute(node_xml(doc, found->second), "id", number)});
    }
    return write_edits(package, presentation->part, doc.text(), std::move(edits), error);
}

namespace {

bool holds_text(const std::string& type) {
    return type == "title" || type == "ctrTitle" || type == "subTitle" || type == "body" || type == "content" || type == "obj";
}

bool write_body(PptxPackage& package, const std::string& part, int shape_id, const std::string& text, std::string& error) {
    const auto slide = load_slide(package, part);
    const auto* shape = slide ? slide->find(shape_id) : nullptr;
    if (!shape || shape->text_body < 0) {
        error = "the placeholder has no text";
        return false;
    }
    auto body = body_with_text(slide->doc, shape->text_body, text, &error);
    if (!body) return false;
    const auto& node = slide->doc.node(shape->text_body);
    return write_edits(package, part, slide->doc.text(), {{node.begin, node.end, std::move(*body)}}, error);
}

} // namespace

std::string ensure_notes_master(PptxPackage& package, std::string& error) {
    const auto main = package.presentation_part();
    if (auto existing = related_part(package, main, "/notesMaster"); !existing.empty()) return existing;
    const auto theme = related_part(package, related_part(package, main, "/slideMaster"), "/theme");
    const auto presentation = read_presentation(package);
    const int masters = presentation ? presentation->doc.child(presentation->doc.root(), "sldMasterIdLst") : -1;
    if (theme.empty() || masters < 0) {
        error = "this file has no slide master, so notes cannot be added";
        return {};
    }
    const std::string part = "ppt/notesMasters/notesMaster1.xml";
    package.write(part, std::string(kXmlHead) + "<p:notesMaster" + kNamespaces +
        "><p:cSld><p:bg><p:bgRef idx=\"1001\"><a:schemeClr val=\"bg1\"/></p:bgRef></p:bg>" + kTreeHead +
        "<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"Slide Image Placeholder 1\"/><p:cNvSpPr><a:spLocks noGrp=\"1\" noRot=\"1\" "
        "noChangeAspect=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"sldImg\" idx=\"2\"/></p:nvPr></p:nvSpPr><p:spPr><a:xfrm>"
        "<a:off x=\"685800\" y=\"1143000\"/><a:ext cx=\"5486400\" cy=\"3086100\"/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/>"
        "</a:prstGeom><a:noFill/><a:ln w=\"12700\"><a:solidFill><a:prstClr val=\"black\"/></a:solidFill></a:ln></p:spPr></p:sp>"
        "<p:sp><p:nvSpPr><p:cNvPr id=\"3\" name=\"Notes Placeholder 2\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr>"
        "<p:ph type=\"body\" sz=\"quarter\" idx=\"3\"/></p:nvPr></p:nvSpPr><p:spPr><a:xfrm><a:off x=\"685800\" y=\"4400550\"/>"
        "<a:ext cx=\"5486400\" cy=\"3600450\"/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></p:spPr>" + kEmptyBody +
        "</p:sp></p:spTree></p:cSld><p:clrMap bg1=\"lt1\" tx1=\"dk1\" bg2=\"lt2\" tx2=\"dk2\" accent1=\"accent1\" "
        "accent2=\"accent2\" accent3=\"accent3\" accent4=\"accent4\" accent5=\"accent5\" accent6=\"accent6\" hlink=\"hlink\" "
        "folHlink=\"folHlink\"/></p:notesMaster>");
    add_content_type(package, part, "application/vnd.openxmlformats-officedocument.presentationml.notesMaster+xml");
    add_relationship(package, part, relation_type("theme"), clone_part(package, theme));
    const auto id = add_relationship(package, main, relation_type("notesMaster"), part);
    const auto& node = presentation->doc.node(masters);
    const auto prefix = name_prefix(node);
    const auto relation = presentation->doc.prefix_for(masters, kRelationTypes).value_or("r");
    if (!write_edits(package, main, presentation->doc.text(), {{node.end, node.end, "<" + prefix + "notesMasterIdLst><" +
            prefix + "notesMasterId " + relation + ":id=\"" + id + "\"/></" + prefix + "notesMasterIdLst>"}}, error)) return {};
    return part;
}

namespace {

std::string create_notes(PptxPackage& package, const std::string& slide, std::string& error) {
    const auto master = ensure_notes_master(package, error);
    if (master.empty()) return {};
    const auto part = next_part_name(package, "ppt/notesSlides/notesSlide1.xml");
    package.write(part, std::string(kXmlHead) + "<p:notes" + kNamespaces + "><p:cSld>" + kTreeHead +
        "<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"Slide Image Placeholder 1\"/><p:cNvSpPr><a:spLocks noGrp=\"1\" noRot=\"1\" "
        "noChangeAspect=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"sldImg\"/></p:nvPr></p:nvSpPr><p:spPr/></p:sp>"
        "<p:sp><p:nvSpPr><p:cNvPr id=\"3\" name=\"Notes Placeholder 2\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr>"
        "<p:ph type=\"body\" idx=\"1\"/></p:nvPr></p:nvSpPr><p:spPr/>" + kEmptyBody +
        "</p:sp></p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:notes>");
    add_content_type(package, part, "application/vnd.openxmlformats-officedocument.presentationml.notesSlide+xml");
    add_relationship(package, part, relation_type("notesMaster"), master);
    add_relationship(package, part, relation_type("slide"), slide);
    add_relationship(package, slide, relation_type("notesSlide"), part);
    return part;
}

// 复制页面时两页可以共用的部件;其它的(图表、SmartArt、嵌入对象)各要一份自己的。
bool can_be_shared(std::string_view type) {
    for (const auto kind : {"/image", "/slideLayout", "/hyperlink", "/slide", "/video", "/audio", "/media", "/font"}) {
        if (ends_with(type, kind)) return true;
    }
    return false;
}

} // namespace

void drop_links(PptxPackage& package, const std::string& part, const std::set<std::string>& ids) {
    const auto raw = package.read(part);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) return;
    std::vector<XmlEdit> edits;
    for (const auto& node : doc->nodes()) {
        if (node.local.substr(0, 5) == "hlink" && ids.count(relation_id(node))) edits.push_back(remove_node_edit(node));
    }
    if (auto next = apply_xml_edits(*raw, std::move(edits))) package.write(part, std::move(*next));
    remove_relationships(package, part, ids);
}

std::string placeholder_shape(const XmlNode& holder, int id, const std::string& name) {
    std::string attributes;
    for (const auto wanted : {"type", "orient", "sz", "idx"}) {
        if (const auto* found = holder.attribute(wanted)) {
            attributes += " " + std::string(wanted) + "=\"" + std::string(found->raw_value) + "\"";
        }
    }
    return "<p:sp><p:nvSpPr><p:cNvPr id=\"" + std::to_string(id) + "\" name=\"" + xml_escape_attribute(name) +
           "\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph" + attributes +
           "/></p:nvPr></p:nvSpPr><p:spPr/>" + kEmptyBody + "</p:sp>";
}

bool is_transitional(const PptxPackage& package) {
    const auto raw = package.read(package.presentation_part());
    return raw && raw->find("http://schemas.openxmlformats.org/presentationml/2006/main") != std::string::npos;
}

bool add_slide(PptxPackage& package, std::size_t after, const std::string& layout,
               const std::vector<std::string>& texts, std::string& error) {
    const auto parts = package.slides();
    if (after >= parts.size()) {
        error = "there is no slide " + std::to_string(after + 1) + "; the deck has " + std::to_string(parts.size());
        return false;
    }
    std::string chosen;
    if (layout.empty()) {
        chosen = related_part(package, parts[after], "/slideLayout");
        // 封面后面接着的不会又是封面:用母版里排在它后面的那个版式。
        const auto current = load_slide(package, chosen);
        const bool cover = current && std::any_of(current->shapes.begin(), current->shapes.end(),
                                                  [](const ShapeInfo& shape) { return shape.placeholder == "ctrTitle"; });
        const auto all = layouts(package);
        const auto at = std::find_if(all.begin(), all.end(), [&chosen](const auto& item) { return item.part == chosen; });
        if (cover && at != all.end() && at + 1 != all.end()) chosen = (at + 1)->part;
    } else {
        std::string names;
        for (const auto& item : layouts(package)) {
            if (item.name == layout && chosen.empty()) chosen = item.part;
            names += (names.empty() ? "\"" : ", \"") + item.name + "\"";
        }
        if (chosen.empty()) {
            error = "there is no layout \"" + layout + "\"; available: " + names;
            return false;
        }
    }
    const auto model = chosen.empty() ? std::nullopt : load_slide(package, chosen);
    if (!model) {
        error = "the layout cannot be read";
        return false;
    }
    std::string shapes;
    std::vector<int> writable;
    int id = 1;
    for (const auto& shape : model->shapes) {
        if (shape.placeholder.empty() || shape.depth > 0 || shape.placeholder == "dt" || shape.placeholder == "ftr" ||
            shape.placeholder == "sldNum") continue;
        ++id;
        if (holds_text(shape.placeholder)) writable.push_back(id);
        shapes += placeholder_shape(model->doc.node(model->doc.descendant(shape.node, "ph")), id, shape.name);
    }
    if (texts.size() > writable.size()) {
        error = "this layout has " + std::to_string(writable.size()) + " text placeholders but " +
                std::to_string(texts.size()) + " texts were given";
        return false;
    }
    const auto part = next_part_name(package, "ppt/slides/slide1.xml");
    package.write(part, std::string(kXmlHead) + "<p:sld" + kNamespaces + "><p:cSld>" + kTreeHead + shapes +
        "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sld>");
    add_content_type(package, part, "application/vnd.openxmlformats-officedocument.presentationml.slide+xml");
    add_relationship(package, part, relation_type("slideLayout"), chosen);
    for (std::size_t i = 0; i < texts.size(); ++i) {
        if (!write_body(package, part, writable[i], texts[i], error)) return false;
    }
    return insert_slide(package, after + 1, part, error);
}

bool duplicate_slide(PptxPackage& package, std::size_t index, std::string& error) {
    const auto presentation = read_presentation(package);
    if (!presentation || !check_index(*presentation, index, error)) return false;
    const auto source = package.slides()[index];
    const auto content = package.read(source);
    if (!content) {
        error = "the slide cannot be read";
        return false;
    }
    const auto part = next_part_name(package, source);
    const auto links = package.relationships(source);
    package.write(part, *content);
    copy_content_type(package, source, part);
    if (const auto raw = package.read(relationships_part(source))) package.write(relationships_part(part), *raw);
    std::map<std::string, std::string> targets;
    std::set<std::string> dropped;
    for (const auto& link : links) {
        if (link.external || can_be_shared(link.type) || !package.has(link.target)) continue;
        if (ends_with(link.type, "/comments")) {
            dropped.insert(link.id);
        } else if (ends_with(link.type, "/notesSlide")) {
            const auto notes = next_part_name(package, link.target);
            package.write(notes, package.read(link.target).value_or(std::string{}));
            copy_content_type(package, link.target, notes);
            if (const auto raw = package.read(relationships_part(link.target))) package.write(relationships_part(notes), *raw);
            std::map<std::string, std::string> back;
            for (const auto& item : package.relationships(notes)) if (ends_with(item.type, "/slide")) back[item.id] = part;
            retarget_relationships(package, notes, back);
            targets[link.id] = notes;
        } else {
            targets[link.id] = clone_part(package, link.target);
        }
    }
    retarget_relationships(package, part, targets);
    remove_relationships(package, part, dropped);
    return insert_slide(package, index + 1, part, error);
}

bool delete_slide(PptxPackage& package, std::size_t index, std::string& error) {
    const auto presentation = read_presentation(package);
    if (!presentation || !check_index(*presentation, index, error)) return false;
    if (presentation->slides.size() == 1) {
        error = "the last slide cannot be deleted";
        return false;
    }
    const auto before = reachable_parts(package);
    const auto victim = package.slides()[index];
    const auto& doc = presentation->doc;
    const auto& entry = doc.node(presentation->slides[index]);
    const auto link = relation_id(entry);
    std::vector<XmlEdit> edits{remove_node_edit(entry)};
    if (const auto found = presentation->section_entry.find(entry.value("id")); found != presentation->section_entry.end()) {
        edits.push_back(remove_node_edit(doc.node(found->second)));
    }
    for (const int item : doc.descendants(doc.root(), "sld")) { // 自定义放映
        if (relation_id(doc.node(item)) == link) edits.push_back(remove_node_edit(doc.node(item)));
    }
    if (!write_edits(package, presentation->part, doc.text(), std::move(edits), error)) return false;
    remove_relationships(package, presentation->part, {link});
    for (const auto& other : package.slides()) {
        std::set<std::string> ids;
        for (const auto& item : package.relationships(other)) if (!item.external && item.target == victim) ids.insert(item.id);
        if (!ids.empty()) drop_links(package, other, ids);
    }
    const auto after = reachable_parts(package);
    for (const auto& part : before) if (!after.count(part)) remove_part(package, part);
    return true;
}

bool move_slide(PptxPackage& package, std::size_t from, std::size_t to, std::string& error) {
    const auto presentation = read_presentation(package);
    if (!presentation || !check_index(*presentation, from, error) || !check_index(*presentation, to, error)) return false;
    if (from == to) return true;
    const auto& doc = presentation->doc;
    const auto& slides = presentation->slides;
    const auto& entry = doc.node(slides[from]);
    const auto& target = doc.node(slides[to]);
    const auto place = to > from ? target.end : target.begin;
    std::vector<XmlEdit> edits{remove_node_edit(entry), {place, place, node_xml(doc, slides[from])}};
    const auto own = presentation->section_entry.find(entry.value("id"));
    const auto next = presentation->section_entry.find(target.value("id"));
    if (own != presentation->section_entry.end() && next != presentation->section_entry.end()) {
        const auto& anchor = doc.node(next->second);
        const auto spot = to > from ? anchor.end : anchor.begin;
        edits.push_back(remove_node_edit(doc.node(own->second)));
        edits.push_back({spot, spot, node_xml(doc, own->second)});
    }
    return write_edits(package, presentation->part, doc.text(), std::move(edits), error);
}

bool set_hidden(PptxPackage& package, std::size_t index, bool hidden, std::string& error) {
    const auto presentation = read_presentation(package);
    if (!presentation || !check_index(*presentation, index, error)) return false;
    const auto part = package.slides()[index];
    const auto raw = package.read(part);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) {
        error = "the slide cannot be read";
        return false;
    }
    const auto& root = doc->node(doc->root());
    const auto* show = root.attribute("show");
    if (hidden) return write_edits(package, part, *raw, {set_attribute_edit(root, "show", "0")}, error);
    return !show || write_edits(package, part, *raw, {{show->begin, show->end, ""}}, error);
}

bool set_notes(PptxPackage& package, std::size_t index, const std::string& text, std::string& error) {
    const auto presentation = read_presentation(package);
    if (!presentation || !check_index(*presentation, index, error)) return false;
    const auto slide = package.slides()[index];
    auto part = related_part(package, slide, "/notesSlide");
    if (part.empty()) {
        if (text.empty()) return true;
        if (!is_transitional(package)) {
            error = "this file uses the strict Open XML variant; new content cannot be added";
            return false;
        }
        part = create_notes(package, slide, error);
        if (part.empty()) return false;
    }
    const auto notes = load_slide(package, part);
    if (notes) {
        for (const auto& shape : notes->shapes) {
            if (shape.placeholder == "body" && shape.text_body >= 0) return write_body(package, part, shape.id, text, error);
        }
    }
    error = "the notes page of this slide has no text placeholder";
    return false;
}

} // namespace acecode::slides
