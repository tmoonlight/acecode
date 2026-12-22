#include "sheet_sizes.hpp"

#include "ooxml/xml_scan.hpp"

#include <algorithm>
#include <cstdlib>
#include <utility>
#include <vector>

namespace acecode::documents {
namespace {

using namespace acecode::ooxml;

std::pair<int, int> span_of(const XmlNode& column) {
    const int first = std::max(1, std::atoi(column.value("min").c_str()));
    return {first, std::min(kMaxColumn, std::max(first, std::atoi(column.value("max").c_str())))};
}

SheetSize size_of(const std::map<int, SheetSize>& sizes, int at) {
    const auto found = sizes.find(at);
    return found == sizes.end() ? SheetSize{} : found->second;
}

// 一个 <col>。old 是原来管这几列的那个,格式、隐藏照旧;宽度变了就不再是「刚好放得下」。
std::string column_element(const std::string& prefix, int first, int last, const XmlNode* old, const SheetSize* size) {
    std::string rest;
    if (old) {
        for (const auto& item : old->attributes) {
            if (item.name == "min" || item.name == "max") continue;
            if (size && (item.name == "width" || item.name == "customWidth" || item.name == "bestFit")) continue;
            rest += " " + std::string(item.name) + "=\"" + std::string(item.raw_value) + "\"";
        }
    }
    if (size && !size->value.empty()) rest += " width=\"" + size->value + "\"";
    if (size && !size->custom.empty()) rest += " customWidth=\"" + size->custom + "\"";
    if (rest.empty()) return {};
    return "<" + prefix + "col min=\"" + std::to_string(first) + "\" max=\"" + std::to_string(last) + "\"" + rest + "/>";
}

XmlEdit column_edit(const Sheet& sheet, const std::map<int, SheetSize>& changes) {
    const auto& doc = sheet.frame();
    const int list = doc.child(doc.root(), "cols");
    std::string items;
    // [first, last] 这几列:改过的单独写,挨着的同一种宽度写在一起。
    const auto cover = [&items, &changes, &sheet](int first, int last, const XmlNode* old) {
        while (first <= last) {
            const auto change = changes.lower_bound(first);
            const bool changed = change != changes.end() && change->first == first;
            int end = changed || change == changes.end() ? last : std::min(last, change->first - 1);
            if (changed) {
                auto next = change;
                for (end = first; end < last && ++next != changes.end() && next->first == end + 1 && next->second == change->second; ++end) {}
            }
            if (changed || old) items += column_element(sheet.prefix(), first, end, old, changed ? &change->second : nullptr);
            first = end + 1;
        }
    };
    int done = 0;
    for (const int item : list < 0 ? std::vector<int>{} : doc.children(list, "col")) {
        const auto [first, last] = span_of(doc.node(item));
        cover(done + 1, first - 1, nullptr);
        cover(first, last, &doc.node(item));
        done = std::max(done, last);
    }
    cover(done + 1, kMaxColumn, nullptr);
    if (!items.empty()) items = "<" + sheet.prefix() + "cols>" + items + "</" + sheet.prefix() + "cols>";
    if (list < 0) return {sheet.data_begin(), sheet.data_begin(), std::move(items)};
    return {sheet.from_frame(doc.node(list).begin), sheet.from_frame(doc.node(list).end), std::move(items)};
}

std::string size_attributes(const SheetSize& size) {
    return (size.value.empty() ? std::string{} : " ht=\"" + size.value + "\"") + (size.custom.empty() ? std::string{} : " customHeight=\"" + size.custom + "\"");
}

// 行的开始标签换上新的行高。没写行号的补上,前面插了新行之后就数不对了。
std::string row_tag(const Sheet& sheet, const SheetRow& row, const SheetSize* size) {
    const auto open = sheet.text().substr(row.begin, row.open_end - row.begin);
    XmlTag tag;
    XmlScanner(open).next(tag);
    std::string head(tag.head);
    if (size) {
        for (const std::string name : {" ht=", " customHeight="}) {
            const auto at = head.find(name);
            if (at == std::string::npos) continue;
            const auto quote = at + name.size();
            head.erase(at, head.find(head[quote], quote + 1) + 1 - at);
        }
        while (!head.empty() && (head.back() == ' ' || head.back() == '/')) head.pop_back();
        head += size_attributes(*size) + (tag.self_closing ? "/" : "");
    }
    if (!row.addressed) head = " r=\"" + std::to_string(row.number) + "\"" + head;
    return "<" + std::string(tag.name) + head + ">";
}

void row_edits(const Sheet& sheet, const std::map<int, SheetSize>& changes, std::vector<XmlEdit>& edits) {
    const auto new_rows = [&sheet](auto from, auto to) {
        std::string out;
        for (; from != to; ++from) {
            const auto size = size_attributes(from->second);
            if (!size.empty()) out += "<" + sheet.prefix() + "row r=\"" + std::to_string(from->first) + "\"" + size + "/>";
        }
        return out;
    };
    auto change = changes.begin();
    for (const auto& row : sheet.rows()) {
        const auto reached = changes.lower_bound(row.number);
        const bool changed = reached != changes.end() && reached->first == row.number;
        auto text = new_rows(change, reached);
        if (changed || !row.addressed) edits.push_back({row.begin, row.open_end, text + row_tag(sheet, row, changed ? &reached->second : nullptr)});
        else if (!text.empty()) edits.push_back({row.begin, row.begin, std::move(text)});
        change = changed ? std::next(reached) : reached;
    }
    auto rest = new_rows(change, changes.end());
    if (rest.empty()) return;
    if (sheet.data_open_end() < sheet.data_end()) {
        edits.push_back({sheet.data_close_begin(), sheet.data_close_begin(), std::move(rest)});
        return;
    }
    // <sheetData/>:一行都没有。
    edits.push_back({sheet.data_begin(), sheet.data_end(), "<" + sheet.prefix() + "sheetData>" + rest + "</" + sheet.prefix() + "sheetData>"});
}

} // namespace

SheetSizes sheet_sizes(const Sheet& sheet) {
    SheetSizes out;
    const auto& doc = sheet.frame();
    for (const int item : doc.children(doc.child(doc.root(), "cols"), "col")) {
        const auto& node = doc.node(item);
        const SheetSize size{node.value("width"), node.value("customWidth")};
        const auto [first, last] = span_of(node);
        if (size != SheetSize{}) for (int column = first; column <= last; ++column) out.columns[column] = size;
    }
    for (const auto& row : sheet.rows()) {
        XmlTag tag;
        XmlScanner(sheet.text(), row.begin).next(tag);
        SheetSize size{tag.value("ht"), tag.value("customHeight")};
        if (size != SheetSize{}) out.rows.emplace_hint(out.rows.end(), row.number, std::move(size));
    }
    return out;
}

std::string write_sheet_sizes(std::string xml, const SheetSizes& changes) {
    const auto sheet = Sheet::parse(std::move(xml));
    if (!sheet) return {};
    std::vector<XmlEdit> edits;
    if (!changes.columns.empty()) edits.push_back(column_edit(*sheet, changes.columns));
    if (!changes.rows.empty()) row_edits(*sheet, changes.rows, edits);
    return apply_xml_edits(sheet->text(), std::move(edits)).value_or(sheet->text());
}

} // namespace acecode::documents
