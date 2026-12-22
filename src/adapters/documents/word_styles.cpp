#include "word_styles.hpp"

#include "ooxml/package_parts.hpp"
#include "ooxml/xml_elements.hpp"

#include <algorithm>
#include <array>

namespace acecode::documents {
namespace {

struct BuiltinStyle {
    const char* name;      // Word 存在文件里的名字
    const char* localized; // 中文界面里的名字
    int half_points;
    int before;
    int after;
    int line;
};

// 与 Word 默认模板里的数值相同。
constexpr std::array<BuiltinStyle, 7> kBuiltin{{
    {"heading 1", "标题1", 44, 340, 330, 578},
    {"heading 2", "标题2", 32, 260, 260, 416},
    {"heading 3", "标题3", 32, 260, 260, 416},
    {"heading 4", "标题4", 28, 280, 290, 376},
    {"heading 5", "标题5", 28, 280, 290, 376},
    {"heading 6", "标题6", 24, 240, 64, 320},
    {"Title", "标题", 32, 240, 60, 0},
}};

std::string folded(const std::string& text) {
    std::string out;
    for (const char c : text) if (c != ' ') out += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    return out;
}

std::string styles_part(const Package& package, const std::string& document) {
    for (const auto& link : package.relationships(document)) {
        const auto slash = link.type.rfind('/');
        if (!link.external && slash != std::string::npos && link.type.substr(slash) == "/styles") return link.target;
    }
    return {};
}

} // namespace

std::string ensure_style(Package& package, WordDocument& document, const std::string& name) {
    const auto wanted = folded(name);
    const auto* builtin = [&wanted]() -> const BuiltinStyle* {
        for (const auto& item : kBuiltin) if (folded(item.name) == wanted || item.localized == wanted) return &item;
        return nullptr;
    }();
    if (const auto* known = document.find_style(name)) return known->id;
    if (!builtin) return {};
    if (const auto* known = document.find_style(builtin->name)) return known->id;

    const auto part = styles_part(package, document.part);
    const auto raw = package.read(part);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc || doc->node(0).self_closing) return {};
    auto id = std::string(builtin->name);
    id.erase(std::remove(id.begin(), id.end(), ' '), id.end());
    id[0] = static_cast<char>(id[0] >= 'a' ? id[0] - 'a' + 'A' : id[0]);
    while (raw->find("\"" + id + "\"") != std::string::npos) id += "0"; // 同编号的已经被别的样式占了
    const auto w = name_prefix(doc->node(0));
    const auto value = [&w](const char* element, const std::string& text) {
        return "<" + w + element + " " + w + "val=\"" + text + "\"/>";
    };
    const bool title = std::string_view(builtin->name) == "Title";
    std::string xml = "<" + w + "style " + w + "type=\"paragraph\" " + w + "styleId=\"" + id + "\">" + value("name", builtin->name);
    if (const auto* base = document.default_style()) xml += value("basedOn", base->id) + value("next", base->id);
    xml += value("uiPriority", title ? "10" : "9") + "<" + w + "qFormat/><" + w + "pPr>";
    if (!title) xml += "<" + w + "keepNext/><" + w + "keepLines/>";
    xml += "<" + w + "spacing " + w + "before=\"" + std::to_string(builtin->before) + "\" " + w + "after=\"" + std::to_string(builtin->after) + "\"";
    if (builtin->line) xml += " " + w + "line=\"" + std::to_string(builtin->line) + "\" " + w + "lineRule=\"auto\"";
    xml += "/>";
    if (title) xml += value("jc", "center");
    xml += value("outlineLvl", title ? "0" : std::string(1, static_cast<char>(builtin->name[8] - 1))) + "</" + w + "pPr><" + w + "rPr><" + w + "b/><" + w + "bCs/>";
    xml += value("sz", std::to_string(builtin->half_points)) + value("szCs", std::to_string(builtin->half_points)) + "</" + w + "rPr></" + w + "style>";
    const auto at = doc->node(0).close_begin;
    auto next = apply_xml_edits(*raw, {{at, at, xml}});
    if (!next) return {};
    package.write(part, std::move(*next));
    WordStyle style;
    style.id = id;
    style.name = builtin->name;
    if (const auto* base = document.default_style()) style.next = base->id;
    document.styles.push_back(std::move(style));
    return id;
}

} // namespace acecode::documents
