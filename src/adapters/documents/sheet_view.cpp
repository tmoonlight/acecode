#include "sheet_view.hpp"

#include "cell_looks.hpp"
#include "ooxml/xml_scan.hpp"

#include <algorithm>
#include <cstdlib>
#include <nlohmann/json.hpp>

namespace acecode::documents {
namespace {

using nlohmann::json;

constexpr std::size_t kMaxChanges = 20000;

json cell_json(const Workbook& workbook, const Sheet& sheet, const SheetCell& cell) {
    json out = json::array({cell.at.row, cell.at.column, cell.style});
    const auto value = workbook.value(sheet, cell);
    switch (value.kind) {
    case CellValue::Kind::Number: out.insert(out.end(), {"n", value.number}); break;
    case CellValue::Kind::Bool: out.insert(out.end(), {"b", value.number != 0}); break;
    case CellValue::Kind::Text: out.insert(out.end(), {"s", value.text}); break;
    case CellValue::Kind::Error: out.insert(out.end(), {"e", value.text}); break;
    case CellValue::Kind::Formula:
    case CellValue::Kind::Blank: out.insert(out.end(), {cell.formula_end ? "?" : "", nullptr}); break;
    }
    if (cell.formula_end) out.push_back(workbook.formula(sheet, cell));
    return out;
}

// 没有内容的格子只在看得见格式时才给。
bool is_visible(const json& styles, int style) {
    return style >= 0 && static_cast<std::size_t>(style) < styles.size() &&
           (styles[static_cast<std::size_t>(style)].contains("fill") || styles[static_cast<std::size_t>(style)].contains("border"));
}

double points(std::string_view text) {
    const double value = std::atof(std::string(text).c_str());
    return value >= 0 && value < 1000 ? value : 0;
}

bool is_on(std::string_view text) { return text == "1" || text == "true"; }

// [行, 高(磅)或 null, 隐藏]
json rows_json(const Sheet& sheet) {
    auto rows = json::array();
    for (const auto& row : sheet.rows()) {
        XmlTag tag;
        XmlScanner(sheet.text(), row.begin).next(tag);
        const auto height = tag.value("ht");
        const bool hidden = is_on(tag.value("hidden"));
        if (!height.empty() || hidden) rows.push_back({row.number, height.empty() ? json() : json(points(height)), hidden});
    }
    return rows;
}

// [第一列, 最后一列, 宽(字符)或 null, 隐藏]
json columns_json(const Sheet& sheet) {
    const auto& doc = sheet.frame();
    auto columns = json::array();
    for (const int item : doc.children(doc.child(doc.root(), "cols"), "col")) {
        const auto& node = doc.node(item);
        const auto width = node.value("width");
        columns.push_back({std::atoi(node.value("min").c_str()), std::atoi(node.value("max").c_str()),
                           width.empty() ? json() : json(points(width)), is_on(node.value("hidden"))});
    }
    return columns;
}

json sheet_json(const Workbook& workbook, int index, const json& styles) {
    const auto* sheet = workbook.sheet(index);
    json out{{"name", workbook.sheets()[static_cast<std::size_t>(index)].name}};
    if (!sheet) return out;
    auto cells = json::array();
    for (const auto& cell : sheet->cells()) {
        if (!cell.empty() || is_visible(styles, cell.style)) cells.push_back(cell_json(workbook, *sheet, cell));
    }
    out["cells"] = std::move(cells);

    out["rows"] = rows_json(*sheet);
    out["columns"] = columns_json(*sheet);
    const auto& doc = sheet->frame();
    auto merges = json::array();
    for (const auto& area : sheet->merged()) if (!area.single()) merges.push_back(range_name(area));
    out["merges"] = std::move(merges);
    const int format = doc.child(doc.root(), "sheetFormatPr");
    if (const double height = format < 0 ? 0 : points(doc.node(format).value("defaultRowHeight")); height > 0) out["row_height"] = height;
    return out;
}

std::string_view cell_xml(const Sheet& sheet, const SheetCell& cell) { return std::string_view(sheet.text()).substr(cell.begin, cell.end - cell.begin); }

std::string strings_of(const Package& package, const Workbook& workbook) {
    for (const auto& link : package.relationships(workbook.part())) {
        constexpr std::string_view kKind = "/sharedStrings";
        if (link.type.size() > kKind.size() && std::string_view(link.type).substr(link.type.size() - kKind.size()) == kKind) {
            return package.read(link.target).value_or("");
        }
    }
    return {};
}

} // namespace

json workbook_view(const ooxml::Package& package, const Workbook& workbook) {
    auto styles = cell_looks(package, workbook.part());
    auto sheets = json::array();
    for (std::size_t i = 0; i < workbook.sheets().size(); ++i) {
        const int index = static_cast<int>(i);
        sheets.push_back(workbook.sheets()[i].worksheet ? sheet_json(workbook, index, styles) : json{{"name", workbook.sheets()[i].name}});
    }
    return {{"styles", std::move(styles)}, {"date1904", workbook.date1904()}, {"sheets", std::move(sheets)}};
}

std::optional<json> workbook_changes(const std::string& before, const std::string& after) {
    const auto old_package = open_workbook(before, nullptr);
    const auto package = open_workbook(after, nullptr);
    const auto old_book = old_package ? Workbook::load(*old_package, nullptr) : nullptr;
    const auto book = package ? Workbook::load(*package, nullptr) : nullptr;
    if (!old_book || !book || old_book->sheets().size() != book->sheets().size()) return std::nullopt;
    if (strings_of(*old_package, *old_book) != strings_of(*package, *book)) return std::nullopt;

    json out{{"sheets", json::array()}};
    std::size_t count = 0;
    for (std::size_t i = 0; i < book->sheets().size(); ++i) {
        const auto& info = book->sheets()[i];
        if (old_book->sheets()[i].name != info.name || old_book->sheets()[i].part != info.part) return std::nullopt;
        if (!info.worksheet || old_package->read(info.part) == package->read(info.part)) continue;
        const auto* was = old_book->sheet(static_cast<int>(i));
        const auto* now = book->sheet(static_cast<int>(i));
        if (!was || !now) return std::nullopt;
        auto cells = json::array();
        const auto add = [&cells, &count](json cell) {
            cells.push_back(std::move(cell));
            return ++count <= kMaxChanges;
        };
        // 两边都按行列排好了序,一起往下走。
        auto left = was->cells().begin();
        auto right = now->cells().begin();
        while (left != was->cells().end() || right != now->cells().end()) {
            const bool gone = right == now->cells().end() || (left != was->cells().end() && left->at < right->at);
            if (gone) {
                if (!add(json::array({left->at.row, left->at.column, 0, "", nullptr}))) return std::nullopt;
                ++left;
                continue;
            }
            const bool same_place = left != was->cells().end() && left->at == right->at;
            if (!same_place || cell_xml(*was, *left) != cell_xml(*now, *right)) {
                if (!add(cell_json(*book, *now, *right))) return std::nullopt;
            }
            if (same_place) ++left;
            ++right;
        }
        json changed{{"name", info.name}, {"cells", std::move(cells)}};
        auto rows = rows_json(*now);
        auto columns = columns_json(*now);
        if (rows != rows_json(*was) || columns != columns_json(*was)) {
            changed["rows"] = std::move(rows);
            changed["columns"] = std::move(columns);
        }
        if (!changed["cells"].empty() || changed.contains("rows")) out["sheets"].push_back(std::move(changed));
    }
    if (auto looks = cell_looks(*package, book->part()); looks != cell_looks(*old_package, old_book->part())) out["styles"] = std::move(looks);
    return out;
}

} // namespace acecode::documents
