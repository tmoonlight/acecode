#include "package_check.hpp"

#include <map>
#include <set>

namespace acecode::ooxml {

void check_part(const Package& package, const std::string& part, const XmlDocument& doc, std::vector<std::string>& problems) {
    for (const auto& prefix : undeclared_prefixes(doc)) problems.push_back("undeclared prefix: " + part + " " + prefix);
    std::set<std::string> ids;
    for (const auto& link : package.relationships(part)) {
        if (!ids.insert(link.id).second) problems.push_back("relationship listed twice: " + part + " " + link.id);
        if (!link.external && !package.has(link.target)) problems.push_back("missing part: " + part + " -> " + link.target);
    }
    const auto relation_prefix = doc.prefix_for(doc.root(), "http://schemas.openxmlformats.org/officeDocument/2006/relationships");
    const auto wanted = relation_prefix ? std::string_view(*relation_prefix) : std::string_view("r");
    for (std::size_t i = 0; i < doc.nodes().size(); ++i) {
        for (const auto& attribute : doc.node(static_cast<int>(i)).attributes) {
            const auto colon = attribute.name.find(':');
            if (colon == std::string_view::npos || attribute.raw_value.empty() || attribute.name.substr(0, colon) != wanted) continue;
            if (!ids.count(xml_unescape(attribute.raw_value))) {
                problems.push_back("unknown relationship: " + part + " " + std::string(attribute.raw_value));
            }
        }
    }
}

void check_part(const Package& package, const std::string& part, std::vector<std::string>& problems) {
    const auto raw = package.read(part);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (doc) check_part(package, part, *doc, problems);
    else problems.push_back("unreadable XML: " + part);
}

void check_content_types(const Package& package, bool all, std::vector<std::string>& problems) {
    const auto raw = package.read("[Content_Types].xml");
    const auto types = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!types) {
        problems.push_back("unreadable XML: [Content_Types].xml");
        return;
    }
    const auto lower = [](std::string text) {
        for (auto& c : text) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return text;
    };
    std::set<std::string> overrides;
    for (const int index : types->children(types->root(), "Override")) {
        const auto name = types->node(index).value("PartName");
        if (!overrides.insert(lower(name)).second) problems.push_back("content type listed twice: " + name);
        if (name.size() > 1 && !package.has(name.substr(1))) problems.push_back("content type without part: " + name);
    }
    if (!all) return;
    std::set<std::string> extensions;
    for (const int index : types->children(types->root(), "Default")) extensions.insert(lower(types->node(index).value("Extension")));
    for (const auto& part : package.parts()) {
        if (part == "[Content_Types].xml" || part.back() == '/') continue;
        const auto dot = part.rfind('.');
        const bool by_extension = dot != std::string::npos && extensions.count(lower(part.substr(dot + 1)));
        if (!by_extension && !overrides.count(lower("/" + part))) problems.push_back("part has no content type: " + part);
    }
}

std::vector<std::string> added_problems(std::vector<std::string> now, const std::vector<std::string>& before) {
    const auto kind = [](const std::string& problem) { return problem.substr(0, problem.find(':')); };
    std::map<std::string, int> known;
    for (const auto& problem : before) ++known[kind(problem)];
    std::vector<std::string> out;
    for (auto& problem : now) if (known[kind(problem)]-- <= 0) out.push_back(std::move(problem));
    return out;
}

} // namespace acecode::ooxml
