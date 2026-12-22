#include "sheet_read.hpp"

#include <algorithm>
#include <map>

namespace acecode::documents {
namespace {

constexpr std::size_t kMaxListed = 40;

std::string quoted(const std::string& text) { return "\"" + text + "\""; }

std::string number_formats(const Workbook& workbook, const Sheet& sheet, const CellRange& range) {
    std::map<std::string, std::vector<CellAt>> used;
    for (const auto* cell : sheet.within(range)) {
        const auto& code = workbook.styles().number_format(cell->style);
        if (!cell->empty() && code != "General") used[code].push_back(cell->at);
    }
    std::string out;
    for (const auto& [code, cells] : used) out += (out.empty() ? "Number formats: " : "; ") + summarized_cells(cells, 6) + " " + code;
    return out.empty() ? out : out + "\n";
}

std::string merged_cells(const Sheet& sheet, const CellRange& range) {
    std::string out;
    std::size_t count = 0;
    for (const auto& area : sheet.merged()) {
        if (!area.overlaps(range)) continue;
        if (++count > kMaxListed) break;
        out += (out.empty() ? "Merged: " : ", ") + range_name(area);
    }
    return out.empty() ? out : out + (count > kMaxListed ? ", …\n" : "\n");
}

} // namespace

std::string summarized_cells(const std::vector<CellAt>& cells, std::size_t limit) {
    // 先并同一列里连着的,再并行范围相同的相邻列。
    auto sorted = cells;
    std::sort(sorted.begin(), sorted.end(), [](CellAt a, CellAt b) { return a.column != b.column ? a.column < b.column : a.row < b.row; });
    std::vector<CellRange> areas;
    for (const auto& at : sorted) {
        if (!areas.empty() && areas.back().last.column == at.column && at.row <= areas.back().last.row + 1) areas.back().last.row = at.row;
        else areas.push_back({at, at});
    }
    std::vector<CellRange> merged;
    for (const auto& area : areas) {
        const auto same = std::find_if(merged.begin(), merged.end(), [&area](const CellRange& item) {
            return item.last.column + 1 == area.first.column && item.first.row == area.first.row && item.last.row == area.last.row;
        });
        if (same == merged.end()) merged.push_back(area);
        else same->last.column = area.last.column;
    }
    std::string out;
    for (std::size_t i = 0; i < merged.size(); ++i) {
        if (i >= limit) return out + " and " + std::to_string(merged.size() - i) + " more areas";
        out += (i ? ", " : "") + range_name(merged[i]);
    }
    return out;
}

std::string describe_cells(const Workbook& workbook, int index, const CellRange& range, std::size_t max_bytes) {
    const auto* sheet = workbook.sheet(index);
    if (!sheet) return {};
    std::string out;
    std::string line;
    int row = 0;
    const auto rest = [&range](int from) { return range_name({{from, range.first.column}, range.last}); };
    const auto cells = sheet->within(range);
    for (const auto* cell : cells) {
        if (cell->empty()) continue;
        if (cell->at.row != row) {
            if (!line.empty()) out += line + "\n";
            line.clear();
            row = cell->at.row;
            if (out.size() > max_bytes) return out + "(stopped here; continue with range \"" + rest(row) + "\")\n";
        }
        if (line.size() > max_bytes) {
            return out + line + "\n(stopped here; continue with range \"" + range_name({cell->at, {row, range.last.column}}) + "\" and then \"" + rest(std::min(row + 1, kMaxRow)) + "\")\n";
        }
        const auto& code = workbook.styles().number_format(cell->style);
        const auto value = described_value(workbook.value(*sheet, *cell), workbook.date1904(), code);
        line += (line.empty() ? "" : " | ") + cell_name(cell->at) + ": ";
        if (cell->formula_end) line += "=" + workbook.formula(*sheet, *cell) + " → " + (cell->value_end ? value : "not calculated yet");
        else line += value;
    }
    return line.empty() ? out : out + line + "\n";
}

std::optional<std::string> describe_workbook(const Workbook& workbook, int index, const std::optional<CellRange>& wanted,
                                             std::size_t max_bytes, std::string& error) {
    const auto* sheet = workbook.sheet(index, &error);
    if (!sheet) return std::nullopt;
    std::string out;
    const auto& sheets = workbook.sheets();
    for (std::size_t i = 0; i < sheets.size(); ++i) {
        out += (i ? ", " : "Sheets: ") + quoted(sheets[i].name);
        if (sheets[i].hidden) out += " (hidden)";
        if (!sheets[i].worksheet) out += " (chart)";
    }
    out += "\n";
    std::size_t listed = 0;
    for (const auto& name : workbook.names()) {
        if (name.name.rfind("_xlnm.", 0) == 0 || name.name.rfind("_xlcn.", 0) == 0) continue;
        if (++listed > kMaxListed) break;
        out += (listed == 1 ? "Names: " : ", ") + name.name + " = " + name.formula.substr(0, 120);
    }
    if (listed) out += listed > kMaxListed ? ", …\n" : "\n";
    const auto used = sheet->used();
    out += "\nSheet " + quoted(sheets[static_cast<std::size_t>(index)].name) + (used ? ", cells with content: " + range_name(*used) : ", empty") + "\n";
    for (const auto& table : workbook.tables()) {
        if (table.sheet != index) continue;
        out += "Table " + table.name + " " + range_name(table.range) + (table.totals_rows ? " (last row is totals)" : "") + "\n";
    }
    for (const auto& pivot : workbook.pivots()) if (pivot.sheet == index) out += "Pivot table " + range_name(pivot.range) + " (cannot be edited)\n";
    if (!used) return out;
    auto range = wanted.value_or(*used);
    range.last.row = std::min(range.last.row, std::max(range.first.row, used->last.row));
    out += merged_cells(*sheet, range) + number_formats(workbook, *sheet, range);
    const auto cells = describe_cells(workbook, index, range, max_bytes > out.size() ? max_bytes - out.size() : 1024);
    return out + (cells.empty() ? "No cells with content in " + range_name(range) + "\n" : cells);
}

} // namespace acecode::documents
