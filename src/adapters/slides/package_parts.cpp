#include "package_parts.hpp"

#include <algorithm>
#include <cctype>
#include <vector>

namespace acecode::slides {
namespace {

constexpr const char* kTypesPart = "[Content_Types].xml";
constexpr const char* kEmptyRelationships =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"></Relationships>";

std::string lowered(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// 往根元素末尾加一个子元素。
void append_to_root(PptxPackage& package, const std::string& part, const std::string& raw, const XmlDocument& doc,
                    const std::string& element) {
    const auto& root = doc.node(doc.root());
    if (root.self_closing) {
        const auto slash = raw.rfind('/', root.open_end);
        auto next = raw.substr(0, slash) + ">" + element + "</" + std::string(root.name) + ">" + raw.substr(root.open_end);
        package.write(part, std::move(next));
        return;
    }
    if (auto next = apply_xml_edits(raw, {{root.close_begin, root.close_begin, element}})) package.write(part, std::move(*next));
}

void add_type_entry(PptxPackage& package, std::string_view kind, std::string_view attribute, const std::string& name,
                    std::string_view type) {
    const auto raw = package.read(kTypesPart);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) return;
    for (const int index : doc->children(doc->root(), kind)) {
        if (lowered(doc->node(index).value(attribute)) == lowered(name)) return;
    }
    const auto& root = doc->node(doc->root());
    const auto prefix = std::string(root.name.substr(0, root.name.size() - root.local.size()));
    append_to_root(package, kTypesPart, *raw, *doc, "<" + prefix + std::string(kind) + " " + std::string(attribute) + "=\"" +
        xml_escape_attribute(name) + "\" ContentType=\"" + std::string(type) + "\"/>");
}

std::string content_type(const PptxPackage& package, const std::string& part) {
    const auto raw = package.read(kTypesPart);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) return {};
    for (const int index : doc->children(doc->root(), "Override")) {
        if (doc->node(index).value("PartName") == "/" + part) return doc->node(index).value("ContentType");
    }
    const auto extension = lowered(part.substr(part.rfind('.') + 1));
    for (const int index : doc->children(doc->root(), "Default")) {
        if (lowered(doc->node(index).value("Extension")) == extension) return doc->node(index).value("ContentType");
    }
    return {};
}

} // namespace

std::string next_part_name(const PptxPackage& package, const std::string& part) {
    const auto dot = part.rfind('.');
    const std::string extension = dot == std::string::npos ? "" : part.substr(dot);
    std::string stem = dot == std::string::npos ? part : part.substr(0, dot);
    while (!stem.empty() && std::isdigit(static_cast<unsigned char>(stem.back()))) stem.pop_back();
    for (int n = 1;; ++n) {
        auto name = stem + std::to_string(n) + extension;
        if (!package.has(name)) return name;
    }
}

void copy_content_type(PptxPackage& package, const std::string& from, const std::string& to) {
    const auto raw = package.read("[Content_Types].xml");
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) return;
    for (const int index : doc->children(doc->root(), "Override")) {
        const auto& node = doc->node(index);
        if (node.value("PartName") != "/" + from) continue;
        // 照抄原来那条登记,只换部件名。
        auto copy = raw->substr(node.begin, node.end - node.begin);
        const auto* name = node.attribute("PartName");
        copy.replace(name->begin - node.begin, name->end - name->begin,
                     "PartName=\"/" + xml_escape_attribute(to) + "\"");
        if (auto next = apply_xml_edits(*raw, {{node.end, node.end, std::move(copy)}})) {
            package.write("[Content_Types].xml", std::move(*next));
        }
        return;
    }
    // 没有单独登记的靠扩展名默认类型(如内嵌的 xlsx),同扩展名不用再登记。
}

void add_content_type(PptxPackage& package, const std::string& part, std::string_view type) {
    add_type_entry(package, "Override", "PartName", "/" + part, type);
}

void add_extension_type(PptxPackage& package, std::string_view extension, std::string_view type) {
    add_type_entry(package, "Default", "Extension", std::string(extension), type);
}

std::string add_relationship(PptxPackage& package, const std::string& part, std::string_view type, const std::string& target,
                             bool external) {
    const auto name = relationships_part(part);
    const auto raw = package.read(name).value_or(kEmptyRelationships);
    const auto doc = XmlDocument::parse(raw);
    if (!doc) return {};
    std::set<std::string> used;
    for (const int index : doc->children(doc->root(), "Relationship")) used.insert(doc->node(index).value("Id"));
    int number = 1;
    while (used.count("rId" + std::to_string(number))) ++number;
    const auto id = "rId" + std::to_string(number);
    const auto& root = doc->node(doc->root());
    const auto prefix = std::string(root.name.substr(0, root.name.size() - root.local.size()));
    append_to_root(package, name, raw, *doc, "<" + prefix + "Relationship Id=\"" + id + "\" Type=\"" + std::string(type) +
        "\" Target=\"" + xml_escape_attribute(external ? target : relative_target(part, target)) + "\"" +
        (external ? " TargetMode=\"External\"" : "") + "/>");
    return id;
}

void remove_relationships(PptxPackage& package, const std::string& part, const std::set<std::string>& ids) {
    const auto name = relationships_part(part);
    const auto raw = package.read(name);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc || ids.empty()) return;
    std::vector<XmlEdit> edits;
    for (const int index : doc->children(doc->root(), "Relationship")) {
        if (ids.count(doc->node(index).value("Id"))) edits.push_back(remove_node_edit(doc->node(index)));
    }
    if (edits.empty()) return;
    if (auto next = apply_xml_edits(*raw, std::move(edits))) package.write(name, std::move(*next));
}

void retarget_relationships(PptxPackage& package, const std::string& part, const std::map<std::string, std::string>& targets) {
    const auto name = relationships_part(part);
    const auto raw = package.read(name);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) return;
    std::vector<XmlEdit> edits;
    for (const int index : doc->children(doc->root(), "Relationship")) {
        const auto& node = doc->node(index);
        const auto found = targets.find(node.value("Id"));
        if (found != targets.end()) {
            edits.push_back(set_attribute_edit(node, "Target", relative_target(part, found->second)));
        }
    }
    if (auto next = apply_xml_edits(*raw, std::move(edits))) package.write(name, std::move(*next));
}

std::string clone_part(PptxPackage& package, const std::string& part) {
    const auto content = package.read(part);
    if (!content) return part;
    const auto to = next_part_name(package, part);
    package.write(to, *content);
    copy_content_type(package, part, to);
    if (const auto links = package.read(relationships_part(part))) {
        const auto original = package.relationships(part);
        package.write(relationships_part(to), *links);
        std::map<std::string, std::string> targets;
        for (const auto& link : original) {
            if (!link.external && package.has(link.target)) targets[link.id] = clone_part(package, link.target);
        }
        retarget_relationships(package, to, targets);
    }
    return to;
}

std::string import_part(const PptxPackage& source, const std::string& part, PptxPackage& package, bool reuse) {
    const auto content = source.read(part);
    if (!content) return {};
    if (reuse && package.read(part) == content) return part;
    const auto to = package.has(part) ? next_part_name(package, part) : part;
    package.write(to, *content);
    const auto type = content_type(source, part);
    if (type != content_type(package, to)) add_content_type(package, to, type);
    const auto links = source.relationships(part);
    if (links.empty()) return to;
    package.write(relationships_part(to), *source.read(relationships_part(part)));
    std::map<std::string, std::string> targets;
    for (const auto& link : links) {
        if (link.external) continue;
        // 图表、SmartArt 牵着的都是自己的部件;牵到页面的会把整页带过来。
        const auto kind = link.type.substr(link.type.rfind('/') + 1);
        if (kind.rfind("slide", 0) == 0 || kind == "notesSlide") return {};
        const auto target = import_part(source, link.target, package, kind == "image");
        if (target.empty()) return {};
        targets[link.id] = target;
    }
    retarget_relationships(package, to, targets);
    return to;
}

std::set<std::string> reachable_parts(const PptxPackage& package) {
    std::set<std::string> seen;
    std::vector<std::string> pending{""};
    while (!pending.empty()) {
        const auto part = std::move(pending.back());
        pending.pop_back();
        for (const auto& link : package.relationships(part)) {
            if (!link.external && package.has(link.target) && seen.insert(link.target).second) pending.push_back(link.target);
        }
    }
    return seen;
}

void remove_part(PptxPackage& package, const std::string& part) {
    package.remove(part);
    package.remove(relationships_part(part));
    const auto raw = package.read(kTypesPart);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) return;
    for (const int index : doc->children(doc->root(), "Override")) {
        if (doc->node(index).value("PartName") != "/" + part) continue;
        if (auto next = apply_xml_edits(*raw, {remove_node_edit(doc->node(index))})) package.write(kTypesPart, std::move(*next));
        return;
    }
}

} // namespace acecode::slides
