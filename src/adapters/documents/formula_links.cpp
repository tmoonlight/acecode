#include "formula_links.hpp"

#include "ooxml/xml_spans.hpp"

#include <algorithm>
#include <set>

namespace acecode::documents {
namespace {

using Kind = FormulaNode::Kind;

constexpr int kLevels = 8;          // 行段从 1 行到全部 1048576 行,每级大 8 倍
constexpr int kMaxNameDepth = 16;   // 名称里再用名称,防止自己指向自己

bool changes_every_time(const std::string& function) {
    static const std::set<std::string> names{"INDIRECT", "OFFSET", "TODAY", "NOW", "RAND", "RANDBETWEEN", "RANDARRAY", "CELL", "INFO"};
    return names.count(function) > 0;
}

std::uint64_t bin_key(int sheet, int column, int level, int bin) {
    return (static_cast<std::uint64_t>(sheet) << 48) | (static_cast<std::uint64_t>(column) << 32) |
           (static_cast<std::uint64_t>(level) << 24) | static_cast<std::uint64_t>(bin);
}

int shift_of(int level) { return level * 3; }

// 能装下 [first, last] 的最小行段。
int level_of(int first, int last) {
    int level = 0;
    while (level < kLevels - 1 && ((first - 1) >> shift_of(level)) != ((last - 1) >> shift_of(level))) ++level;
    return level;
}

class InputReader {
public:
    InputReader(const Workbook& workbook, SheetCellAt at, int rows, int columns)
        : workbook_(workbook), at_(at), rows_(rows), columns_(columns) {}

    void read(const FormulaNode& node, int sheet, int depth) {
        switch (node.kind) {
        case Kind::Reference: reference(node.ref, sheet); break;
        case Kind::Name: name(node, sheet, depth); break;
        case Kind::Table: table(node); break;
        case Kind::Function:
            if (changes_every_time(node.text)) out_.anywhere = true;
            if ((node.text == "SUMIF" || node.text == "AVERAGEIF") && node.children.size() == 3) resized(node, sheet, depth);
            break;
        case Kind::Binary:
            // A1:INDEX(…) 这种范围的另一头要算了才知道。
            if (node.text == ":") out_.anywhere = true;
            break;
        default: break;
        }
        for (const auto& child : node.children) read(child, sheet, depth);
    }

    FormulaInputs take() { return std::move(out_); }

private:
    void reference(const FormulaRef& ref, int sheet) {
        if (!ref.workbook.empty()) {
            out_.anywhere = true;
            return;
        }
        const auto range = moved_range(ref, rows_, columns_);
        if (!range) return; // 移出表外,结果固定是 #REF!
        int first = sheet;
        int last = sheet;
        if (!ref.sheet.empty()) first = last = workbook_.find_sheet(ref.sheet);
        if (!ref.last_sheet.empty()) last = workbook_.find_sheet(ref.last_sheet);
        if (first < 0 || last < 0) {
            out_.anywhere = true;
            return;
        }
        if (first > last) std::swap(first, last);
        for (int i = first; i <= last; ++i) out_.ranges.push_back({i, *range});
    }

    // SUMIF(A1:A9,…,B1) 加的是 B1:B9:第三个参数只看左上角,大小照第一个。
    void resized(const FormulaNode& node, int sheet, int depth) {
        const auto range_of = [&](const FormulaNode& item) -> std::optional<SheetRange> {
            if (item.kind != Kind::Reference && item.kind != Kind::Name && item.kind != Kind::Table) return std::nullopt;
            InputReader inner(workbook_, at_, rows_, columns_);
            inner.read(item, sheet, depth);
            const auto found = inner.take();
            return found.ranges.size() == 1 && !found.anywhere ? std::optional<SheetRange>(found.ranges[0]) : std::nullopt;
        };
        const auto tested = range_of(node.children[0]);
        auto summed = range_of(node.children[2]);
        if (!tested || !summed) {
            out_.anywhere = true;
            return;
        }
        auto& last = summed->range.last;
        const auto& first = summed->range.first;
        // 表格的列连标题行也算在里面,所以往下多算一行。
        last.row = std::min(kMaxRow, std::max(last.row, first.row + tested->range.last.row - tested->range.first.row + 1));
        last.column = std::min(kMaxColumn, std::max(last.column, first.column + tested->range.last.column - tested->range.first.column));
        out_.ranges.push_back(*summed);
    }

    void name(const FormulaNode& node, int sheet, int depth) {
        const auto* found = find_name(workbook_, node, sheet);
        if (!found) {
            // 整张表也可以直接写名字。
            if (const auto* table = workbook_.find_table(node.text)) out_.ranges.push_back({table->sheet, table->range});
            else out_.anywhere = true;
            return;
        }
        const auto formula = depth < kMaxNameDepth ? parse_formula(found->formula) : std::nullopt;
        if (!formula) {
            out_.anywhere = true;
            return;
        }
        // 名称里的相对引用以 A1 为起点,随使用它的格子移动。
        const auto relative = std::any_of(formula->refs.begin(), formula->refs.end(), [](const FormulaRef& ref) {
            return (!ref.whole_columns && !(ref.fixed_row[0] && ref.fixed_row[1])) || (!ref.whole_rows && !(ref.fixed_column[0] && ref.fixed_column[1]));
        });
        if (relative) out_.anywhere = true;
        InputReader inner(workbook_, at_, 0, 0);
        inner.read(formula->root, sheet, depth + 1);
        auto more = inner.take();
        out_.anywhere = out_.anywhere || more.anywhere;
        out_.ranges.insert(out_.ranges.end(), more.ranges.begin(), more.ranges.end());
    }

    void table(const FormulaNode& node) {
        const auto* table = node.text.empty() ? workbook_.table_at(at_.sheet, at_.at) : workbook_.find_table(node.text);
        if (!table) {
            out_.anywhere = true;
            return;
        }
        // 不细分标题行、汇总行,列对上就算整列。
        int first = -1;
        int last = -1;
        for (const auto& item : node.columns) {
            if (item == ":" || item.front() == '#') continue;
            const auto column = std::find_if(table->columns.begin(), table->columns.end(), [&item](const std::string& name) { return same_name(name, item); });
            if (column == table->columns.end()) {
                out_.anywhere = true;
                return;
            }
            const int index = static_cast<int>(column - table->columns.begin());
            first = first < 0 ? index : std::min(first, index);
            last = std::max(last, index);
        }
        auto range = table->range;
        if (first >= 0) {
            range.last.column = range.first.column + last;
            range.first.column += first;
        }
        // 本行引用只看公式所在的那一行。
        if (std::count(node.columns.begin(), node.columns.end(), "#This Row") && at_.sheet == table->sheet) {
            range.first.row = range.last.row = at_.at.row;
        }
        out_.ranges.push_back({table->sheet, range});
    }

    const Workbook& workbook_;
    SheetCellAt at_;
    int rows_;
    int columns_;
    FormulaInputs out_;
};

} // namespace

const WorkbookName* find_name(const Workbook& workbook, const FormulaNode& node, int sheet) {
    const int scope = node.sheet.empty() ? sheet : workbook.find_sheet(node.sheet);
    const WorkbookName* found = nullptr;
    for (const auto& item : workbook.names()) {
        if (!same_name(item.name, node.text) || (item.sheet >= 0 && item.sheet != scope)) continue;
        if (!found || item.sheet >= 0) found = &item;
    }
    return found;
}

FormulaInputs formula_inputs(const Workbook& workbook, const Formula& formula, SheetCellAt at, int rows, int columns) {
    InputReader reader(workbook, at, rows, columns);
    reader.read(formula.root, at.sheet, 0);
    return reader.take();
}

FormulaLinks::FormulaLinks(const Workbook& workbook, std::string* error) {
    for (std::size_t index = 0; index < workbook.sheets().size(); ++index) {
        if (!workbook.sheets()[index].worksheet) continue;
        const int number = static_cast<int>(index);
        const auto* sheet = workbook.sheet(number, error);
        if (!sheet) return;
        struct Master {
            std::optional<Formula> formula;
            CellAt at;
        };
        std::unordered_map<int, Master> masters;
        for (const auto& cell : sheet->cells()) {
            if (!cell.formula_end) continue;
            const auto id = static_cast<std::uint32_t>(formulas_.size());
            formulas_.push_back({{number, cell.at}, sheet->output(cell), false});
            FormulaInputs inputs;
            inputs.anywhere = true; // 解析不了的、模拟运算表,都当成什么都可能用到
            if (cell.formula != SheetCell::Formula::DataTable) {
                const auto raw = sheet->raw_formula(cell);
                if (cell.formula == SheetCell::Formula::Shared) {
                    if (!raw.empty()) masters[cell.shared] = {parse_formula(ooxml::xml_unescape(raw)), cell.at};
                    const auto master = masters.find(cell.shared);
                    if (master != masters.end() && master->second.formula) {
                        inputs = formula_inputs(workbook, *master->second.formula, {number, cell.at}, cell.at.row - master->second.at.row,
                                                cell.at.column - master->second.at.column);
                    }
                } else if (const auto formula = parse_formula(ooxml::xml_unescape(raw))) {
                    inputs = formula_inputs(workbook, *formula, {number, cell.at});
                }
            }
            if (inputs.anywhere) anywhere_.push_back(id);
            else for (const auto& area : inputs.ranges) watch(area, id);
        }
    }
}

void FormulaLinks::watch(const SheetRange& area, std::uint32_t formula) {
    const auto& range = area.range;
    const auto key = std::to_string(area.sheet) + "!" + std::to_string(range.first.row) + "," + std::to_string(range.first.column) + "," +
                     std::to_string(range.last.row) + "," + std::to_string(range.last.column);
    const auto [known, added] = known_.emplace(key, static_cast<std::uint32_t>(watches_.size()));
    if (!added) {
        watches_[known->second].formulas.push_back(formula);
        return;
    }
    watches_.push_back({area, {formula}});
    // 只占一列的按列分开放,跨列的放在第 0 列。
    const int column = range.first.column == range.last.column ? range.first.column : 0;
    const int level = level_of(range.first.row, range.last.row);
    bins_[bin_key(area.sheet, column, level, (range.first.row - 1) >> shift_of(level))].push_back(known->second);
}

void FormulaLinks::collect(std::vector<std::uint32_t>& bucket, const SheetRange& area, std::vector<std::uint32_t>& queue) {
    for (std::size_t i = 0; i < bucket.size();) {
        auto& item = watches_[bucket[i]];
        if (!item.area.range.overlaps(area.range)) {
            ++i;
            continue;
        }
        // 一片区域碰到一次就够了:用到它的公式已经全部记下,从格子里拿掉,后面不用再比。
        for (const auto formula : item.formulas) if (!formulas_[formula].reached) queue.push_back(formula);
        bucket[i] = bucket.back();
        bucket.pop_back();
    }
}

void FormulaLinks::reach(const SheetRange& area, std::vector<std::uint32_t>& queue) {
    const auto& range = area.range;
    for (int level = 0; level < kLevels; ++level) {
        const int first = (range.first.row - 1) >> shift_of(level);
        const int last = (range.last.row - 1) >> shift_of(level);
        for (int bin = first; bin <= last; ++bin) {
            for (int column = range.first.column; column <= range.last.column; ++column) {
                const auto found = bins_.find(bin_key(area.sheet, column, level, bin));
                if (found != bins_.end()) collect(found->second, area, queue);
            }
            const auto wide = bins_.find(bin_key(area.sheet, 0, level, bin));
            if (wide != bins_.end()) collect(wide->second, area, queue);
        }
    }
}

std::vector<SheetCellAt> FormulaLinks::affected(const std::vector<SheetCellAt>& changed) {
    std::vector<std::uint32_t> queue;
    for (const auto& cell : changed) reach({cell.sheet, {cell.at, cell.at}}, queue);
    if (!changed.empty()) queue.insert(queue.end(), anywhere_.begin(), anywhere_.end());
    std::vector<SheetCellAt> out;
    while (!queue.empty()) {
        const auto id = queue.back();
        queue.pop_back();
        auto& item = formulas_[id];
        if (item.reached) continue;
        item.reached = true;
        out.push_back(item.at);
        reach({item.at.sheet, item.output}, queue);
    }
    std::sort(out.begin(), out.end());
    std::vector<SheetCellAt> own = changed;
    std::sort(own.begin(), own.end());
    out.erase(std::remove_if(out.begin(), out.end(), [&own](const SheetCellAt& at) { return std::binary_search(own.begin(), own.end(), at); }), out.end());
    return out;
}

} // namespace acecode::documents
