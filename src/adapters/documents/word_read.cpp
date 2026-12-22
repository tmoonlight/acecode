#include "word_read.hpp"

#include "ooxml/xml_elements.hpp"
#include "word_text.hpp"

#include <algorithm>
#include <cstdlib>
#include <nlohmann/json.hpp>

namespace acecode::documents {
namespace {

using nlohmann::json;

// 列表的层级;不在列表里返回 -1。只看直接写在段落上的编号,样式带的编号由样式名说明。
int list_level(const XmlDocument& doc, int paragraph) {
    const int numbering = doc.child(doc.child(paragraph, "pPr"), "numPr");
    if (numbering < 0) return -1;
    const auto value = [&doc, numbering](std::string_view name) {
        const int child = doc.child(numbering, name);
        return child < 0 ? std::string{} : doc.node(child).value(name_prefix(doc.node(child)) + "val");
    };
    if (value("numId") == "0") return -1;
    return std::atoi(value("ilvl").c_str());
}

std::string style_label(const WordDocument& document, int node, const WordLine& content) {
    const auto id = paragraph_style(*document.doc, node);
    const auto* style = id.empty() ? nullptr : document.style_by_id(id);
    std::string out = style && !style->is_default ? style->name : std::string{};
    if (const int level = list_level(*document.doc, node); level >= 0) {
        out += (out.empty() ? "" : "; ") + std::string("list level ") + std::to_string(level + 1);
    }
    if (content.revised) out += (out.empty() ? "" : "; ") + std::string("tracked changes");
    return out;
}

bool has_equation(const WordLine& line) {
    return std::any_of(line.atoms.begin(), line.atoms.end(), [](const WordAtom& atom) {
        return atom.kind == WordAtom::Kind::Object && atom.text == "[[equation]]";
    });
}

} // namespace

std::string describe_word(const Package&, const WordDocument& document, std::size_t first, std::size_t last,
                          std::size_t max_bytes) {
    std::string out;
    int table = 0;
    for (std::size_t i = first; i <= last && i <= document.paragraphs.size(); ++i) {
        const auto& paragraph = document.paragraphs[i - 1];
        std::string line;
        if (paragraph.table != table) {
            table = paragraph.table;
            if (table > 0) {
                const auto& info = document.tables[static_cast<std::size_t>(table) - 1];
                line = "Table " + std::to_string(table) + " (" + std::to_string(info.rows) + " rows, " +
                       std::to_string(info.columns) + " columns)\n";
            } else {
                line = "End of table\n";
            }
        }
        line += std::to_string(i);
        if (paragraph.table) line += " r" + std::to_string(paragraph.row) + "c" + std::to_string(paragraph.column);
        const auto content = read_line(*document.doc, paragraph.node, paragraph.fields);
        if (const auto label = style_label(document, paragraph.node, content); !label.empty()) line += " {" + label + "}";
        line += ": " + content.text + "\n";
        if (!out.empty() && out.size() + line.size() > max_bytes) {
            return out + "(stopped here; continue with paragraphs \"" + std::to_string(i) + "-" + std::to_string(last) + "\")\n";
        }
        out += line;
    }
    return out;
}

json word_outline(const WordDocument& document) {
    json paragraphs = json::array();
    for (std::size_t i = 0; i < document.paragraphs.size(); ++i) {
        const auto& paragraph = document.paragraphs[i];
        const auto line = read_line(*document.doc, paragraph.node, paragraph.fields);
        json item{{"n", i + 1}, {"text", line.text}};
        if (const auto style = paragraph_style(*document.doc, paragraph.node); !style.empty()) item["style"] = style;
        if (paragraph.table) item["cell"] = json::array({paragraph.table, paragraph.row, paragraph.column});
        if (line.revised) item["locked"] = "revision";
        else if (has_equation(line)) item["locked"] = "equation";
        else if (std::any_of(line.atoms.begin(), line.atoms.end(), [](const WordAtom& atom) {
                     return atom.kind != WordAtom::Kind::Object && !atom.text.empty() && !atom.locked.empty();
                 })) item["locked"] = "generated";
        paragraphs.push_back(std::move(item));
    }
    json styles = json::array();
    for (const auto& style : document.styles) {
        json item{{"id", style.id}, {"name", style.name}};
        if (style.is_default) item["default"] = true;
        if (!style.next.empty()) item["next"] = style.next;
        styles.push_back(std::move(item));
    }
    return {{"paragraphs", std::move(paragraphs)}, {"styles", std::move(styles)}};
}

std::optional<WordPreviewCopy> word_preview_copy(const Package& package, const WordDocument& document) {
    const auto& doc = *document.doc;
    WordPreviewCopy out;
    out.prefix = "_ace_p";
    while (doc.text().find("\"" + out.prefix) != std::string::npos) out.prefix += "x";
    const auto& w = document.prefix;
    std::vector<XmlEdit> edits;
    edits.reserve(document.paragraphs.size());
    for (std::size_t i = 0; i < document.paragraphs.size(); ++i) {
        const int index = document.paragraphs[i].node;
        const auto& node = doc.node(index);
        const auto id = std::to_string(9000000 + i);
        auto mark = "<" + w + "bookmarkStart " + w + "id=\"" + id + "\" " + w + "name=\"" + out.prefix + std::to_string(i + 1) +
                    "\"/><" + w + "bookmarkEnd " + w + "id=\"" + id + "\"/>";
        if (node.self_closing) {
            auto open = doc.text().substr(node.begin, node.end - node.begin);
            open = open.substr(0, open.rfind('/')) + ">";
            edits.push_back({node.begin, node.end, open + mark + "</" + std::string(node.name) + ">"});
            continue;
        }
        const int properties = doc.child(index, "pPr");
        const auto at = properties < 0 ? node.open_end : doc.node(properties).end;
        edits.push_back({at, at, std::move(mark)});
    }
    // 脚注、尾注的序号是预览库画上去的,原文里没有。在引用前也放一个标记,页面好把它们认出来。
    int references = 0;
    for (const auto* kind : {"footnoteReference", "endnoteReference"}) {
        for (const int index : doc.descendants(doc.root(), kind)) {
            const int run = doc.node(index).parent;
            if (doc.node(run).local != "r") continue;
            const auto id = std::to_string(9500000 + references);
            const auto at = doc.node(run).begin;
            edits.push_back({at, at, "<" + w + "bookmarkStart " + w + "id=\"" + id + "\" " + w + "name=\"" + out.prefix + "r" + std::to_string(references++) +
                                         "\"/><" + w + "bookmarkEnd " + w + "id=\"" + id + "\"/>"});
        }
    }
    // 预览库不认表格、行、单元格里的内容控件,里面的内容整块不画(模板里很常见)。副本里去掉这层壳。
    for (std::size_t i = 0; i < doc.nodes().size(); ++i) {
        const auto& node = doc.nodes()[i];
        if (node.local != "sdt") continue;
        int holder = node.parent;
        while (holder >= 0 && (doc.node(holder).local == "sdt" || doc.node(holder).local == "sdtContent")) holder = doc.node(holder).parent;
        if (holder < 0) continue;
        const auto& name = doc.node(holder).local;
        const int content = doc.child(static_cast<int>(i), "sdtContent");
        if (content < 0 || doc.node(content).self_closing || (name != "tbl" && name != "tr" && name != "tc")) continue;
        edits.push_back({node.begin, doc.node(content).open_end, ""});
        edits.push_back({doc.node(content).close_begin, node.end, ""});
    }
    auto next = apply_xml_edits(doc.text(), std::move(edits));
    const auto original = package.save();
    auto copy = next && original ? Package::open(*original) : nullptr;
    if (!copy) return std::nullopt;
    copy->write(document.part, std::move(*next));
    auto bytes = copy->save();
    if (!bytes) return std::nullopt;
    out.bytes = std::move(*bytes);
    return out;
}

} // namespace acecode::documents
