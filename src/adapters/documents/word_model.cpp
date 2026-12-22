#include "word_model.hpp"

#include "ooxml/xml_elements.hpp"
#include "word_text.hpp"

#include <algorithm>

namespace acecode::documents {
namespace {

void note(std::string* error, const char* message) { if (error) *error = message; }

std::string folded(const std::string& text) {
    std::string out;
    for (const char c : text) {
        if (c == ' ') continue;
        out += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    }
    return out;
}

std::string child_value(const XmlDocument& doc, int parent, std::string_view name) {
    const int child = doc.child(parent, name);
    if (child < 0) return {};
    const auto& node = doc.node(child);
    return node.value(name_prefix(node) + "val");
}

std::vector<WordStyle> read_styles(const Package& package, const std::string& part) {
    std::vector<WordStyle> out;
    for (const auto& link : package.relationships(part)) {
        constexpr std::string_view kKind = "/styles";
        const std::string_view type = link.type;
        if (link.external || type.size() < kKind.size() || type.substr(type.size() - kKind.size()) != kKind) continue;
        const auto raw = package.read(link.target);
        const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
        if (!doc) continue;
        for (const int index : doc->children(doc->root(), "style")) {
            const auto& node = doc->node(index);
            const auto prefix = name_prefix(node);
            if (node.value(prefix + "type") != "paragraph") continue;
            WordStyle style;
            style.id = node.value(prefix + "styleId");
            style.name = child_value(*doc, index, "name");
            style.next = child_value(*doc, index, "next");
            const auto flag = node.value(prefix + "default");
            style.is_default = flag == "1" || flag == "true" || flag == "on";
            if (style.next == style.id) style.next.clear();
            out.push_back(std::move(style));
        }
    }
    return out;
}

// 文档顺序走一遍,给正文里的段落编号。节点按文档顺序编号,所以一趟循环就够。
void number_paragraphs(WordDocument& out, int body) {
    const auto& doc = *out.doc;
    const auto& nodes = doc.nodes();
    std::map<int, int> table_of;   // w:tbl 节点 → 表格序号
    std::map<int, int> row_of;     // w:tr → 行号
    std::map<int, int> column_of;  // w:tc → 列号
    FieldStack fields;
    auto next_field = doc.text().find("fldChar"); // 下一个域标记的位置
    const auto stop = doc.node(body).end;
    for (int i = body + 1; i < static_cast<int>(nodes.size()) && doc.node(i).begin < stop; ++i) {
        const auto& node = doc.node(i);
        if (node.local == "txbxContent") {
            // 文本框里的段落不编号,整段跳过。
            while (i + 1 < static_cast<int>(nodes.size()) && doc.node(i + 1).begin < node.end) ++i;
            continue;
        }
        if (node.local == "tbl") {
            WordTable table;
            table.node = i;
            out.tables.push_back(table);
            table_of[i] = static_cast<int>(out.tables.size());
        } else if (node.local == "tr") {
            const int table = doc.ancestor(i, "tbl");
            const auto known = table_of.find(table);
            if (known != table_of.end()) row_of[i] = ++out.tables[static_cast<std::size_t>(known->second) - 1].rows;
        } else if (node.local == "tc") {
            const int row = doc.ancestor(i, "tr");
            int count = 1;
            for (auto it = column_of.rbegin(); it != column_of.rend(); ++it) {
                if (doc.ancestor(it->first, "tr") == row) {
                    count = it->second + 1;
                    break;
                }
                if (it->first < row) break;
            }
            column_of[i] = count;
            const auto known = table_of.find(doc.ancestor(i, "tbl"));
            if (known != table_of.end()) {
                auto& table = out.tables[static_cast<std::size_t>(known->second) - 1];
                table.columns = std::max(table.columns, count);
            }
        } else if (node.local == "p") {
            WordParagraph paragraph;
            paragraph.node = i;
            const int cell = doc.ancestor(i, "tc");
            if (cell >= 0) {
                paragraph.column = column_of[cell];
                paragraph.row = row_of[doc.ancestor(cell, "tr")];
                paragraph.table = table_of[doc.ancestor(cell, "tbl")];
            }
            paragraph.fields = fields;
            // 只有带域标记的段落才会改变状态,别的不用细读。
            if (next_field < node.begin) next_field = doc.text().find("fldChar", node.begin);
            if (next_field < node.end) fields = read_line(doc, i, std::move(fields)).fields_after;
            out.paragraphs.push_back(std::move(paragraph));
        }
    }
}

} // namespace

bool FieldFrame::generated() const {
    const auto start = instruction.find_first_not_of(" \t");
    if (start == std::string::npos) return true;
    auto name = instruction.substr(start, instruction.find_first_of(" \t\\\"", start) - start);
    std::transform(name.begin(), name.end(), name.begin(),
                   [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; });
    return name != "HYPERLINK" && name != "FORMTEXT";
}

const WordStyle* WordDocument::style_by_id(const std::string& id) const {
    for (const auto& style : styles) if (style.id == id) return &style;
    return nullptr;
}

const WordStyle* WordDocument::find_style(const std::string& name) const {
    const auto wanted = folded(name);
    for (const auto& style : styles) if (folded(style.name) == wanted) return &style;
    for (const auto& style : styles) if (folded(style.id) == wanted) return &style;
    return nullptr;
}

const WordStyle* WordDocument::default_style() const {
    for (const auto& style : styles) if (style.is_default) return &style;
    return nullptr;
}

std::unique_ptr<Package> open_word(std::string bytes, std::string* error) {
    auto package = Package::open(std::move(bytes), error);
    if (package && package->main_part("document").empty()) {
        note(error, "not a Word document");
        return nullptr;
    }
    return package;
}

std::optional<WordDocument> load_word(const Package& package, std::string* error) {
    WordDocument out;
    out.part = package.main_part("document");
    auto raw = package.read(out.part);
    auto doc = raw ? XmlDocument::parse(std::move(*raw)) : std::nullopt;
    const int body = doc ? doc->child(doc->root(), "body") : -1;
    if (body < 0) {
        note(error, "the document body cannot be read");
        return std::nullopt;
    }
    out.doc = std::make_unique<XmlDocument>(std::move(*doc));
    out.prefix = name_prefix(out.doc->node(body));
    out.styles = read_styles(package, out.part);
    number_paragraphs(out, body);
    return out;
}

WordSettings word_settings(const Package& package, const WordDocument& document) {
    WordSettings out;
    const auto on = [](const std::string& flag) { return flag == "1" || flag == "true" || flag == "on"; };
    for (const auto& link : package.relationships(document.part)) {
        constexpr std::string_view kKind = "/settings";
        const std::string_view type = link.type;
        if (link.external || type.size() < kKind.size() || type.substr(type.size() - kKind.size()) != kKind) continue;
        const auto raw = package.read(link.target);
        const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
        if (!doc) continue;
        if (const int limit = doc->child(doc->root(), "documentProtection"); limit >= 0) {
            const auto& node = doc->node(limit);
            const auto prefix = name_prefix(node);
            if (on(node.value(prefix + "enforcement"))) out.protection = node.value(prefix + "edit");
            if (out.protection == "none") out.protection.clear();
        }
        if (const int track = doc->child(doc->root(), "trackRevisions"); track >= 0) {
            const auto value = doc->node(track).value(name_prefix(doc->node(track)) + "val");
            out.track_changes = value.empty() || on(value);
        }
    }
    return out;
}

std::string paragraph_style(const XmlDocument& doc, int paragraph) {
    return child_value(doc, doc.child(paragraph, "pPr"), "pStyle");
}

} // namespace acecode::documents
