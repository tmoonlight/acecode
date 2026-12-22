#include "calc_cells.hpp"

#include "ooxml/xml_spans.hpp"

#include <algorithm>

namespace acecode::documents::calc {
namespace {

bool holds_array(const SheetCell& cell) { return cell.formula == SheetCell::Formula::Array || cell.formula == SheetCell::Formula::DataTable; }

// 一格的 XML 单独解析,撤销时换回来的就是这种。
std::optional<Sheet> single_cell(const std::string& prefix, CellAt at, const std::string& raw) {
    const auto row = std::to_string(at.row);
    return Sheet::parse("<" + prefix + "worksheet><" + prefix + "sheetData><" + prefix + "row r=\"" + row + "\">" + raw + "</" + prefix + "row></" + prefix +
                        "sheetData></" + prefix + "worksheet>");
}

} // namespace

const CalcCell* CalcColumn::find(int row) const {
    const auto found = std::lower_bound(cells.begin(), cells.end(), row, [](const CalcCell& cell, int wanted) { return cell.row < wanted; });
    return found != cells.end() && found->row == row ? &*found : nullptr;
}

CalcCells::CalcCells(const Workbook& workbook, const std::map<int, CellChanges>& changes, const std::vector<SheetCellAt>& stale)
    : workbook_(workbook), changes_(changes), stale_(stale) {}

bool CalcCells::stale(const SheetCellAt& at) const { return std::binary_search(stale_.begin(), stale_.end(), at); }

CalcCells::SheetData& CalcCells::sheet(int index) {
    auto& out = sheets_[index];
    if (out.ready) return out;
    out.ready = true;
    out.columns.resize(1);
    const auto* source = workbook_.sheet(index);
    if (!source) return out;
    out.readable = true;
    const auto& doc = source->frame();
    const int settings = doc.child(doc.root(), "sheetPr");
    const auto lotus = settings < 0 ? std::string{} : doc.node(settings).value("transitionEvaluation");
    out.other_rules = lotus == "1" || lotus == "true";
    const auto changes = changes_.find(index);
    const auto changed = [&](CellAt at) -> const CellChange* {
        if (changes == changes_.end()) return nullptr;
        const auto found = changes->second.find(at);
        return found != changes->second.end() && found->second.new_content() ? &found->second : nullptr;
    };
    int last = 0;
    for (std::size_t i = 0; i < source->cells().size(); ++i) {
        const auto& cell = source->cells()[i];
        if (cell.empty()) continue;
        last = std::max(last, cell.at.column);
        if (static_cast<std::size_t>(cell.at.column) >= out.cells.size()) out.cells.resize(static_cast<std::size_t>(cell.at.column) + 1);
        out.cells[static_cast<std::size_t>(cell.at.column)].push_back(static_cast<std::uint32_t>(i));
        if (holds_array(cell) && !changed(cell.at) && (!cell.value_end || stale({index, cell.at}))) out.blocked.push_back(source->output(cell));
    }
    if (changes != changes_.end()) {
        for (const auto& [at, change] : changes->second) {
            if (!change.new_content()) continue;
            last = std::max(last, at.column);
            if (!change.raw || change.raw->empty()) continue;
            const auto alone = single_cell(source->prefix(), at, *change.raw);
            if (alone && !alone->cells().empty() && holds_array(alone->cells().front())) out.blocked.push_back(alone->output(alone->cells().front()));
        }
    }
    out.columns.resize(static_cast<std::size_t>(last) + 1);
    out.cells.resize(static_cast<std::size_t>(last) + 1);
    return out;
}

int CalcCells::last_column(int index) { return static_cast<int>(sheet(index).columns.size()) - 1; }

bool CalcCells::blocked(const SheetRange& area) {
    const auto& data = sheet(area.sheet);
    return !data.readable || std::any_of(data.blocked.begin(), data.blocked.end(), [&area](const CellRange& range) { return range.overlaps(area.range); });
}

const CalcColumn& CalcCells::column(int index, int number) {
    static const CalcColumn kNone;
    auto& data = sheet(index);
    if (number < 1 || static_cast<std::size_t>(number) >= data.columns.size()) return kNone;
    auto& out = data.columns[static_cast<std::size_t>(number)];
    if (!out.loaded) load(index, number, out);
    return out;
}

std::shared_ptr<const Formula> CalcCells::parsed(const std::string& text) const {
    auto formula = parse_formula(text);
    if (!formula || !argument_problem(formula->root).empty()) return nullptr;
    return std::make_shared<const Formula>(std::move(*formula));
}

void CalcCells::add(CalcColumn& out, CellAt at, int index, std::shared_ptr<const Formula> formula, int rows, int columns) {
    PendingFormula item;
    item.at = {index, at};
    if (!sheet(index).other_rules) item.formula = std::move(formula);
    item.rows = rows;
    item.columns = columns;
    out.has_pending = true;
    out.cells.push_back({at.row, static_cast<int>(pending_.size()), {}});
    pending_.push_back(std::move(item));
}

void CalcCells::add_changed(CalcColumn& out, CellAt at, int index, const CellChange& change) {
    if (change.raw) {
        if (change.raw->empty()) return;
        const auto alone = single_cell(workbook_.sheet(index)->prefix(), at, *change.raw);
        if (!alone || alone->cells().empty()) return add(out, at, index, nullptr, 0, 0);
        const auto& cell = alone->cells().front();
        if (cell.formula_end) return add(out, at, index, holds_array(cell) ? nullptr : parsed(ooxml::xml_unescape(alone->raw_formula(cell))), 0, 0);
        if (auto value = workbook_.value(*alone, cell); value.kind != CellValue::Kind::Blank) out.cells.push_back({at.row, -1, std::move(value)});
    } else if (change.value->kind == CellValue::Kind::Formula) {
        add(out, at, index, parsed(change.value->text), 0, 0);
    } else if (change.value->kind != CellValue::Kind::Blank) {
        out.cells.push_back({at.row, -1, *change.value});
    }
}

void CalcCells::load(int index, int number, CalcColumn& out) {
    out.loaded = true;
    const auto* source = workbook_.sheet(index);
    if (!source) return;
    std::vector<std::pair<CellAt, const CellChange*>> changed;
    if (const auto changes = changes_.find(index); changes != changes_.end()) {
        for (const auto& [at, change] : changes->second) if (at.column == number && change.new_content()) changed.push_back({at, &change});
    }
    auto next = changed.begin();
    for (const auto i : sheet(index).cells[static_cast<std::size_t>(number)]) {
        const auto& cell = source->cells()[i];
        for (; next != changed.end() && next->first.row < cell.at.row; ++next) add_changed(out, next->first, index, *next->second);
        if (next != changed.end() && next->first.row == cell.at.row) {
            add_changed(out, next->first, index, *next->second);
            ++next;
            continue;
        }
        if (cell.formula_end && !holds_array(cell) && (!cell.value_end || stale({index, cell.at}))) {
            const auto raw = source->raw_formula(cell);
            const auto* master = cell.formula == SheetCell::Formula::Shared && raw.empty() ? workbook_.shared_master(*source, cell) : &cell;
            if (!master || master == &cell) {
                add(out, cell.at, index, master ? parsed(ooxml::xml_unescape(raw)) : nullptr, 0, 0);
                continue;
            }
            auto known = shared_.find(master);
            if (known == shared_.end()) known = shared_.emplace(master, parsed(ooxml::xml_unescape(source->raw_formula(*master)))).first;
            add(out, cell.at, index, known->second, cell.at.row - master->at.row, cell.at.column - master->at.column);
            continue;
        }
        if (auto value = workbook_.value(*source, cell); value.kind != CellValue::Kind::Blank) out.cells.push_back({cell.at.row, -1, std::move(value)});
    }
    for (; next != changed.end(); ++next) add_changed(out, next->first, index, *next->second);
}

} // namespace acecode::documents::calc
