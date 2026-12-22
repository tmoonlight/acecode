#include "workbook.hpp"

#include "formula.hpp"
#include "ooxml/xml_elements.hpp"
#include "ooxml/xml_scan.hpp"

#include <algorithm>
#include <cstdlib>
#include <nlohmann/json.hpp>

namespace acecode::documents {
namespace {

bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

bool is_true(const std::string& text) { return text == "1" || text == "true"; }

std::optional<XmlDocument> read_xml(const Package& package, const std::string& part) {
    auto raw = package.read(part);
    return raw ? XmlDocument::parse(std::move(*raw)) : std::nullopt;
}

// 带命名空间前缀的 id 属性(r:id),前缀随文件而变。
std::string relation_id(const XmlNode& node) {
    for (const auto& attribute : node.attributes) {
        if (attribute.name != "id" && ends_with(attribute.name, ":id")) return xml_unescape(attribute.raw_value);
    }
    return {};
}

WorkbookTable read_table(const XmlDocument& doc, const std::string& part, int sheet) {
    WorkbookTable out;
    out.part = part;
    out.sheet = sheet;
    const auto& root = doc.node(doc.root());
    out.name = root.value("displayName");
    if (const auto range = parse_range(root.value("ref"))) out.range = *range;
    if (const auto* header = root.attribute("headerRowCount")) out.header_rows = std::atoi(std::string(header->raw_value).c_str());
    out.totals_rows = std::atoi(root.value("totalsRowCount").c_str());
    for (const int column : doc.children(doc.child(doc.root(), "tableColumns"), "tableColumn")) {
        out.columns.push_back(decode_cell_text(doc.node(column).value("name")));
    }
    return out;
}

// 一条带格式的文字(<si>、<is>)里显示的内容:拼起各段 <t>,注音不算。
std::string rich_text(std::string_view xml) {
    XmlScanner scanner(xml);
    XmlTag tag;
    std::string out;
    while (scanner.next(tag)) {
        if (tag.closing || tag.self_closing) continue;
        if (tag.local != "t" && tag.local != "rPh") continue;
        const auto begin = tag.end;
        const bool shown = tag.local == "t";
        const auto space = tag.value("xml:space");
        const auto close = scanner.skip(tag);
        if (close == std::string_view::npos) break;
        if (shown) out += shown_text(xml_unescape(xml.substr(begin, close - begin)), space);
    }
    return decode_cell_text(out);
}

std::vector<std::string> read_strings(const std::string& xml) {
    std::vector<std::string> out;
    XmlScanner scanner(xml);
    XmlTag tag;
    while (scanner.next(tag)) {
        if (tag.closing || tag.local != "si") continue;
        const auto begin = tag.end;
        const auto close = scanner.skip(tag);
        if (close == std::string_view::npos) break;
        out.push_back(close > begin ? rich_text(std::string_view(xml).substr(begin, close - begin)) : std::string{});
    }
    return out;
}

} // namespace

bool same_name(std::string_view a, std::string_view b) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [lower](char x, char y) { return lower(x) == lower(y); });
}

std::unique_ptr<Package> open_workbook(std::string bytes, std::string* error) {
    auto package = Package::open(std::move(bytes), error);
    if (package && package->main_part("workbook").empty()) {
        if (error) *error = package->has("xl/workbook.bin") ? "binary .xlsb workbooks are not supported" : "not an Excel workbook";
        return nullptr;
    }
    return package;
}

std::unique_ptr<Workbook> Workbook::load(const Package& package, std::string* error) {
    auto out = std::make_unique<Workbook>();
    out->package_ = &package;
    out->part_ = package.main_part("workbook");
    const auto doc = read_xml(package, out->part_);
    if (!doc) {
        if (error) *error = "the workbook cannot be read";
        return nullptr;
    }
    const auto date = doc->child(doc->root(), "workbookPr");
    out->date1904_ = date >= 0 && is_true(doc->node(date).value("date1904"));
    if (const int calc = doc->child(doc->root(), "calcPr"); calc >= 0) {
        const auto full = doc->node(calc).value("fullPrecision");
        out->shown_precision_ = full == "0" || full == "false";
    }
    out->external_count_ = static_cast<int>(doc->children(doc->child(doc->root(), "externalReferences"), "externalReference").size());

    std::map<std::string, Relationship> links;
    std::string styles;
    for (auto& link : package.relationships(out->part_)) {
        if (ends_with(link.type, "/sharedStrings")) out->strings_part_ = link.target;
        if (ends_with(link.type, "/styles")) styles = link.target;
        auto id = link.id;
        links.emplace(std::move(id), std::move(link));
    }
    for (const int item : doc->children(doc->child(doc->root(), "sheets"), "sheet")) {
        const auto& node = doc->node(item);
        WorkbookSheet sheet;
        sheet.name = node.value("name");
        const auto state = node.value("state");
        sheet.hidden = state == "hidden" || state == "veryHidden";
        const auto link = links.find(relation_id(node));
        if (link != links.end()) {
            sheet.part = link->second.target;
            sheet.worksheet = ends_with(link->second.type, "/worksheet");
        }
        out->sheets_.push_back(std::move(sheet));
    }
    for (const int item : doc->children(doc->child(doc->root(), "definedNames"), "definedName")) {
        const auto& node = doc->node(item);
        WorkbookName name;
        name.name = node.value("name");
        if (const auto* sheet = node.attribute("localSheetId")) name.sheet = std::atoi(std::string(sheet->raw_value).c_str());
        name.formula = doc->text_of(item);
        out->names_.push_back(std::move(name));
    }
    for (std::size_t i = 0; i < out->sheets_.size(); ++i) {
        if (!out->sheets_[i].worksheet) continue;
        for (const auto& link : package.relationships(out->sheets_[i].part)) {
            if (link.external) continue;
            const bool table = ends_with(link.type, "/table");
            if (!table && !ends_with(link.type, "/pivotTable")) continue;
            const auto part = read_xml(package, link.target);
            if (!part) continue;
            if (table) {
                out->tables_.push_back(read_table(*part, link.target, static_cast<int>(i)));
                continue;
            }
            const int location = part->child(part->root(), "location");
            const auto range = location < 0 ? std::nullopt : parse_range(part->node(location).value("ref"));
            if (range) out->pivots_.push_back({static_cast<int>(i), *range});
        }
    }
    out->parsed_.resize(out->sheets_.size());
    out->styles_ = std::make_unique<StyleBook>(styles.empty() ? std::string{} : package.read(styles).value_or(std::string{}));
    return out;
}

int Workbook::find_sheet(const std::string& name) const {
    for (std::size_t i = 0; i < sheets_.size(); ++i) if (same_name(sheets_[i].name, name)) return static_cast<int>(i);
    return -1;
}

const WorkbookTable* Workbook::find_table(const std::string& name) const {
    for (const auto& table : tables_) if (same_name(table.name, name)) return &table;
    return nullptr;
}

const WorkbookTable* Workbook::table_at(int sheet, CellAt at) const {
    for (const auto& table : tables_) if (table.sheet == sheet && table.range.contains(at)) return &table;
    return nullptr;
}

const Sheet* Workbook::sheet(int index, std::string* error) const {
    auto& slot = parsed_[static_cast<std::size_t>(index)];
    if (slot) return slot.get();
    const auto& info = sheets_[static_cast<std::size_t>(index)];
    if (!info.worksheet) {
        if (error) *error = "\"" + info.name + "\" is a chart sheet and has no cells";
        return nullptr;
    }
    auto raw = package_->read(info.part);
    auto parsed = raw ? Sheet::parse(std::move(*raw), error) : std::nullopt;
    if (!parsed) {
        if (error && !raw) *error = "the sheet \"" + info.name + "\" cannot be read";
        return nullptr;
    }
    slot = std::make_unique<Sheet>(std::move(*parsed));
    return slot.get();
}

const std::string& Workbook::shared_text(int index) const {
    static const std::string kEmpty;
    if (!strings_) strings_ = read_strings(package_->read(strings_part_).value_or(std::string{}));
    return index >= 0 && static_cast<std::size_t>(index) < strings_->size() ? (*strings_)[static_cast<std::size_t>(index)] : kEmpty;
}

CellValue Workbook::value(const Sheet& sheet, const SheetCell& cell) const {
    if (!cell.value_end) return {};
    const auto raw = sheet.raw_value(cell);
    switch (cell.type) {
    case SheetCell::Type::Shared: return CellValue::of_text(shared_text(std::atoi(std::string(raw).c_str())));
    case SheetCell::Type::Inline: return CellValue::of_text(rich_text(raw));
    case SheetCell::Type::Text: return CellValue::of_text(decode_cell_text(xml_unescape(raw)));
    case SheetCell::Type::Bool: return CellValue::of_bool(raw == "1" || raw == "true");
    case SheetCell::Type::Error: return CellValue::of_error(xml_unescape(raw));
    case SheetCell::Type::Date: return value_from_json(xml_unescape(raw), date1904_);
    case SheetCell::Type::Number: break;
    }
    if (raw.empty()) return {};
    return CellValue::of_number(std::strtod(std::string(raw).c_str(), nullptr));
}

std::string Workbook::formula(const Sheet& sheet, const SheetCell& cell) const {
    if (!cell.formula_end) return {};
    const auto own = sheet.raw_formula(cell);
    if (cell.formula == SheetCell::Formula::DataTable) return "TABLE()";
    if (cell.formula != SheetCell::Formula::Shared || !own.empty()) return shown_formula(xml_unescape(own));
    const auto* master = shared_master(sheet, cell);
    if (!master) return "?";
    const auto text = xml_unescape(sheet.raw_formula(*master));
    return shown_formula(moved_formula(text, cell.at.row - master->at.row, cell.at.column - master->at.column).value_or(text));
}

const SheetCell* Workbook::shared_master(const Sheet& sheet, const SheetCell& cell) const {
    auto known = shared_.find(&sheet);
    if (known == shared_.end()) {
        std::map<int, std::vector<const SheetCell*>> masters;
        for (const auto& item : sheet.cells()) {
            if (item.formula == SheetCell::Formula::Shared && !sheet.raw_formula(item).empty()) masters[item.shared].push_back(&item);
        }
        known = shared_.emplace(&sheet, std::move(masters)).first;
    }
    const auto group = known->second.find(cell.shared);
    if (group == known->second.end()) return nullptr;
    const SheetCell* out = group->second.front();
    for (const auto* item : group->second) {
        if (cell.at < item->at) break;
        out = item;
    }
    return out;
}

} // namespace acecode::documents
