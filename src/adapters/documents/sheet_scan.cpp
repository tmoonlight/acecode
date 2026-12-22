#include "sheet_scan.hpp"

#include "ooxml/xml_scan.hpp"

#include <algorithm>
#include <cstdlib>

namespace acecode::documents {
namespace {

using acecode::ooxml::XmlDocument;
using acecode::ooxml::XmlScanner;
using acecode::ooxml::XmlTag;

constexpr std::size_t kMaxSheetBytes = 256ull * 1024 * 1024;

struct ScanError {
    const char* message;
};

int whole_number(std::string_view text) {
    int value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9' || value > 100000000) return -1;
        value = value * 10 + (c - '0');
    }
    return text.empty() ? -1 : value;
}

SheetCell::Type cell_type(std::string_view text) {
    if (text == "s") return SheetCell::Type::Shared;
    if (text == "str") return SheetCell::Type::Text;
    if (text == "inlineStr") return SheetCell::Type::Inline;
    if (text == "b") return SheetCell::Type::Bool;
    if (text == "e") return SheetCell::Type::Error;
    if (text == "d") return SheetCell::Type::Date;
    return SheetCell::Type::Number;
}

std::uint32_t narrow(std::size_t value) { return static_cast<std::uint32_t>(value); }

std::size_t close_of(XmlScanner& scanner, const XmlTag& tag) {
    const auto at = scanner.skip(tag);
    if (at == std::string_view::npos) throw ScanError{"the worksheet is not well formed"};
    return at;
}

// <c> 里的 <f>、<v>、<is>。tag 是刚读到的 <c>。
void read_cell(XmlScanner& scanner, const XmlTag& tag, const std::string& text, SheetCell& cell) {
    cell.begin = narrow(tag.begin);
    cell.open_end = cell.end = narrow(tag.end);
    cell.type = cell_type(tag.raw("t"));
    cell.style = std::max(0, whole_number(tag.raw("s")));
    if (tag.self_closing) return;
    XmlTag inner;
    while (true) {
        if (!scanner.next(inner)) throw ScanError{"the worksheet is not well formed"};
        if (inner.closing) break;
        const auto begin = inner.begin;
        const auto name = inner.local;
        if (name == "f") {
            const auto kind = inner.raw("t");
            cell.formula = kind == "shared" ? SheetCell::Formula::Shared : kind == "array" ? SheetCell::Formula::Array
                         : kind == "dataTable" ? SheetCell::Formula::DataTable : SheetCell::Formula::Plain;
            if (cell.formula == SheetCell::Formula::Shared) cell.shared = whole_number(inner.raw("si"));
        }
        const auto close = close_of(scanner, inner);
        const auto end = inner.self_closing ? close : text.find('>', close) + 1;
        if (name == "f") {
            cell.formula_begin = narrow(begin);
            cell.formula_end = narrow(end);
        } else if (name == "v" || (name == "is" && cell.type == SheetCell::Type::Inline)) {
            cell.value_begin = narrow(begin);
            cell.value_end = narrow(end);
        }
    }
    if (inner.local != "c") throw ScanError{"the worksheet is not well formed"};
    cell.end = narrow(inner.end);
}

std::string_view inner_text(std::string_view element) {
    const auto open = element.find('>');
    const auto close = element.rfind("</");
    if (open == std::string_view::npos || close == std::string_view::npos || close <= open) return {};
    return element.substr(open + 1, close - open - 1);
}

} // namespace

std::optional<Sheet> Sheet::parse(std::string xml, std::string* error) {
    if (xml.size() > kMaxSheetBytes) {
        if (error) *error = "the worksheet is too large";
        return std::nullopt;
    }
    Sheet out;
    out.text_ = std::make_unique<std::string>(std::move(xml));
    const auto& text = *out.text_;
    try {
        XmlScanner scanner(text);
        XmlTag tag;
        bool found = false;
        while (scanner.next(tag)) {
            if (tag.local != "sheetData" || tag.closing) continue;
            found = true;
            break;
        }
        if (!found) throw ScanError{"the worksheet has no cell data"};
        out.prefix_ = std::string(tag.name.substr(0, tag.name.size() - tag.local.size()));
        const auto data_name = std::string(tag.name);
        out.data_begin_ = tag.begin;
        out.data_open_end_ = out.data_close_begin_ = out.data_end_ = tag.end;
        const bool filled = !tag.self_closing;
        while (filled) {
            if (!scanner.next(tag)) throw ScanError{"the worksheet is not well formed"};
            if (tag.closing) {
                if (tag.local != "sheetData") throw ScanError{"the worksheet is not well formed"};
                out.data_close_begin_ = tag.begin;
                out.data_end_ = tag.end;
                break;
            }
            if (tag.local != "row") {
                close_of(scanner, tag);
                continue;
            }
            SheetRow row;
            const int previous = out.rows_.empty() ? 0 : out.rows_.back().number;
            const auto number = tag.raw("r");
            row.addressed = !number.empty();
            row.number = row.addressed ? whole_number(number) : previous + 1;
            if (row.number <= previous || row.number > kMaxRow) throw ScanError{"the rows of the worksheet are out of order"};
            const auto custom = tag.raw("customFormat");
            if (custom == "1" || custom == "true") row.style = std::max(0, whole_number(tag.raw("s")));
            row.begin = narrow(tag.begin);
            row.open_end = row.close_begin = row.end = narrow(tag.end);
            row.first_cell = out.cells_.size();
            const bool has_cells = !tag.self_closing;
            int column = 0;
            while (has_cells) {
                if (!scanner.next(tag)) throw ScanError{"the worksheet is not well formed"};
                if (tag.closing) {
                    if (tag.local != "row") throw ScanError{"the worksheet is not well formed"};
                    row.close_begin = narrow(tag.begin);
                    row.end = narrow(tag.end);
                    break;
                }
                if (tag.local != "c") {
                    close_of(scanner, tag);
                    continue;
                }
                SheetCell cell;
                const auto address = tag.raw("r");
                cell.addressed = !address.empty();
                const auto at = cell.addressed ? parse_cell(address) : std::optional<CellAt>(CellAt{row.number, column + 1});
                if (!at || at->row != row.number || at->column <= column || at->column > kMaxColumn) {
                    throw ScanError{"the cells of the worksheet are out of order"};
                }
                cell.at = *at;
                column = at->column;
                read_cell(scanner, tag, text, cell);
                out.cells_.push_back(cell);
            }
            row.cell_count = out.cells_.size() - row.first_cell;
            out.rows_.push_back(row);
        }
        const auto placeholder = "<" + data_name + "/>";
        out.frame_data_size_ = placeholder.size();
        auto frame = XmlDocument::parse(text.substr(0, out.data_begin_) + placeholder + text.substr(out.data_end_));
        if (!frame) throw ScanError{"the worksheet is not well formed"};
        out.frame_ = std::make_unique<XmlDocument>(std::move(*frame));
    } catch (const ScanError& problem) {
        if (error) *error = problem.message;
        return std::nullopt;
    }
    return out;
}

const SheetCell* Sheet::find(CellAt at) const {
    const auto found = std::lower_bound(cells_.begin(), cells_.end(), at, [](const SheetCell& cell, CellAt wanted) { return cell.at < wanted; });
    return found != cells_.end() && found->at == at ? &*found : nullptr;
}

std::vector<const SheetCell*> Sheet::within(const CellRange& range) const {
    std::vector<const SheetCell*> out;
    auto row = std::lower_bound(rows_.begin(), rows_.end(), range.first.row, [](const SheetRow& item, int wanted) { return item.number < wanted; });
    for (; row != rows_.end() && row->number <= range.last.row; ++row) {
        const auto first = cells_.begin() + static_cast<std::ptrdiff_t>(row->first_cell);
        const auto last = first + static_cast<std::ptrdiff_t>(row->cell_count);
        auto cell = std::lower_bound(first, last, range.first.column, [](const SheetCell& item, int wanted) { return item.at.column < wanted; });
        for (; cell != last && cell->at.column <= range.last.column; ++cell) out.push_back(&*cell);
    }
    return out;
}

std::optional<CellRange> Sheet::used() const {
    std::optional<CellRange> out;
    for (const auto& cell : cells_) {
        if (cell.empty()) continue;
        if (!out) out = CellRange{cell.at, cell.at};
        out->last.row = cell.at.row;
        out->first.column = std::min(out->first.column, cell.at.column);
        out->last.column = std::max(out->last.column, cell.at.column);
    }
    return out;
}

std::string_view Sheet::raw_value(const SheetCell& cell) const {
    return inner_text(std::string_view(*text_).substr(cell.value_begin, cell.value_end - cell.value_begin));
}

std::string_view Sheet::raw_formula(const SheetCell& cell) const {
    return inner_text(std::string_view(*text_).substr(cell.formula_begin, cell.formula_end - cell.formula_begin));
}

std::string Sheet::formula_attribute(const SheetCell& cell, std::string_view name) const {
    if (!cell.formula_end) return {};
    XmlTag tag;
    return XmlScanner(*text_, cell.formula_begin).next(tag) ? tag.value(name) : std::string{};
}

CellRange Sheet::output(const SheetCell& cell) const {
    if (cell.formula == SheetCell::Formula::Array || cell.formula == SheetCell::Formula::DataTable) {
        if (const auto range = parse_range(formula_attribute(cell, "ref"))) return *range;
    }
    return {cell.at, cell.at};
}

std::vector<CellRange> Sheet::merged() const {
    std::vector<CellRange> out;
    const auto& doc = frame();
    for (const int item : doc.children(doc.child(doc.root(), "mergeCells"), "mergeCell")) {
        if (const auto range = parse_range(doc.node(item).value("ref"))) out.push_back(*range);
    }
    return out;
}

int Sheet::column_style(int column) const {
    const auto& doc = frame();
    for (const int item : doc.children(doc.child(doc.root(), "cols"), "col")) {
        const auto& node = doc.node(item);
        if (column >= std::atoi(node.value("min").c_str()) && column <= std::atoi(node.value("max").c_str())) {
            return std::atoi(node.value("style").c_str());
        }
    }
    return 0;
}

} // namespace acecode::documents
