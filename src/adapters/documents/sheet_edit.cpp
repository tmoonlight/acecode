#include "sheet_edit.hpp"

#include "formula_eval.hpp"
#include "formula_links.hpp"
#include "ooxml/edit_params.hpp"
#include "ooxml/package_parts.hpp"
#include "ooxml/xml_elements.hpp"
#include "ooxml/xml_scan.hpp"
#include "sheet_read.hpp"
#include "sheet_sizes.hpp"
#include "sheet_write.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace acecode::documents {
namespace {

using namespace ooxml::edit;
using Done = std::string; // 做了什么,一句英文

std::string related_part(const Package& package, const std::string& owner, std::string_view kind) {
    for (const auto& link : package.relationships(owner)) {
        const auto slash = link.type.rfind('/');
        if (!link.external && slash != std::string::npos && std::string_view(link.type).substr(slash + 1) == kind && package.has(link.target)) return link.target;
    }
    return {};
}

std::optional<XmlDocument> parsed_part(const Package& package, const std::string& part) {
    auto raw = part.empty() ? std::nullopt : package.read(part);
    return raw ? XmlDocument::parse(std::move(*raw)) : std::nullopt;
}

constexpr long long kMaxCells = 200000;
constexpr std::size_t kMaxReportBytes = 6 * 1024;
constexpr std::size_t kMaxListedResults = 12;
constexpr std::size_t kMaxTextLength = 32767;
constexpr std::size_t kMaxFormulaLength = 8192;

// 结果是一整片的函数。写成普通公式时 Excel 只显示第一个,所以不让直接写。
const std::set<std::string>& spilling_functions() {
    static const std::set<std::string> names{"FILTER", "UNIQUE", "SORT", "SORTBY", "SEQUENCE", "RANDARRAY", "TRANSPOSE", "VSTACK", "HSTACK",
        "TOCOL", "TOROW", "WRAPROWS", "WRAPCOLS", "TAKE", "DROP", "CHOOSEROWS", "CHOOSECOLS", "EXPAND", "TEXTSPLIT", "MAP", "SCAN", "BYROW",
        "BYCOL", "MAKEARRAY"};
    return names;
}

void check_tables(const Workbook& workbook, const FormulaNode& node, SheetCellAt at) {
    if (node.kind == FormulaNode::Kind::Table) {
        const auto* table = node.text.empty() ? workbook.table_at(at.sheet, at.at) : workbook.find_table(node.text);
        if (!table) fail(node.text.empty() ? "the formula names a table column but the cell is not in a table" : "there is no table \"" + node.text + "\"");
        for (const auto& column : node.columns) {
            if (column == ":" || column.front() == '#') continue;
            if (std::none_of(table->columns.begin(), table->columns.end(), [&column](const std::string& name) { return same_name(name, column); })) {
                fail("table " + table->name + " has no column \"" + column + "\"");
            }
        }
    }
    for (const auto& child : node.children) check_tables(workbook, child, at);
}

class SheetEditor {
public:
    explicit SheetEditor(Package& package) : package_(package) {
        std::string error;
        workbook_ = Workbook::load(package, &error);
        if (!workbook_) fail(error);
    }

    Done run(const json& edit) {
        if (!edit.is_object()) fail("each edit must be an object");
        const auto action = text_param(edit, "action");
        if (action == "set_cells") return set_cells(edit);
        if (action == "clear") return clear(edit);
        if (action == "format") return format(edit);
        if (action == "resize") return resize(edit);
        fail("unknown action \"" + action + "\"");
    }

    // 撤销用,见 restore_sheet_edits。
    std::vector<std::string> restore(const Package& before, const Package& after) {
        std::string error;
        const auto was = Workbook::load(before, &error);
        const auto now = was ? Workbook::load(after, &error) : nullptr;
        if (!now) fail(error);
        const auto named = [](const Workbook& book, const std::string& part) {
            const auto& sheets = book.sheets();
            const auto found = std::find_if(sheets.begin(), sheets.end(), [&part](const WorkbookSheet& item) { return item.part == part; });
            return found == sheets.end() ? -1 : static_cast<int>(found - sheets.begin());
        };
        std::vector<std::string> parts{workbook_->part(), related_part(package_, workbook_->part(), "styles")};
        bool cells_changed = false;
        for (std::size_t i = 0; i < was->sheets().size(); ++i) {
            const auto& part = was->sheets()[i].part;
            if (!was->sheets()[i].worksheet) continue;
            const int there = named(*now, part);
            const int here = named(*workbook_, part);
            if (there < 0) fail(kChangedAgain);
            if (here < 0) {
                if (before.read(part) != after.read(part)) fail(kChangedAgain);
                continue;
            }
            parts.push_back(part);
            if (before.read(part) == after.read(part)) continue;
            cells_changed = restore_cells(*was, static_cast<int>(i), *now, there, here) || cells_changed;
            restore_sizes(*was->sheet(static_cast<int>(i)), *now->sheet(there), here);
        }
        if (cells_changed) require_same_tables(before, *was);
        DocumentEditResult ignored;
        finish(ignored);
        return parts;
    }

    void finish(DocumentEditResult& result) {
        drop_unchanged();
        const auto changed = changed_cells();
        bool formulas_changed = false;
        if (!changed.empty()) {
            std::string error;
            FormulaLinks links(*workbook_, &error);
            if (!error.empty()) fail(error);
            formulas_changed = hand_over_shared_formulas();
            const auto stale = recalculate(changed, links.affected(changed));
            if (links.count() || formulas_changed) recalculate_on_load();
            report_stale(stale, result);
        }
        for (std::size_t i = 0; i < workbook_->sheets().size(); ++i) {
            const int index = static_cast<int>(i);
            const auto cells = changes_.find(index);
            const auto sizes = sizes_.find(index);
            const bool filled = cells != changes_.end() && !cells->second.empty();
            if (!filled && sizes == sizes_.end()) continue;
            auto xml = filled ? write_cells(sheet(index), cells->second) : sheet(index).text();
            if (sizes != sizes_.end()) xml = write_sheet_sizes(std::move(xml), sizes->second);
            package_.write(sheet_info(index).part, std::move(xml));
        }
        if (formulas_changed) remove_calculation_chain();
        rename_table_columns();
        write_styles();
        result.after = report();
    }

private:
    const WorkbookSheet& sheet_info(int index) const { return workbook_->sheets()[static_cast<std::size_t>(index)]; }

    const Sheet& sheet(int index) const {
        std::string error;
        const auto* found = workbook_->sheet(index, &error);
        if (!found) fail(error);
        return *found;
    }

    int sheet_param(const json& edit) const {
        const auto& sheets = workbook_->sheets();
        const auto name = optional_text(edit, "sheet");
        if (name.empty() && sheets.size() == 1) return 0;
        const int index = name.empty() ? -1 : workbook_->find_sheet(name);
        if (index >= 0) return index;
        std::string known;
        for (const auto& item : sheets) known += (known.empty() ? "" : ", ") + item.name;
        fail(name.empty() ? "sheet is missing; the workbook has " + known : "there is no sheet \"" + name + "\"; the workbook has " + known);
    }

    CellRange range_param(const json& edit) const {
        const auto text = text_param(edit, "range");
        const auto range = parse_range(text);
        if (!range) fail("\"" + text + "\" is not a range such as B2 or B2:D9");
        return *range;
    }

    std::string address(int index, CellAt at) const { return sheet_info(index).name + "!" + cell_name(at); }

    // ---- 撤销 ----

    // 填进去的东西一样不一样:公式不比结果,别处改了它依赖的格子时结果自然会变。
    static bool same_input(const Sheet& a, const SheetCell* x, const Sheet& b, const SheetCell* y) {
        const auto absent = [](const SheetCell* cell) { return !cell || (cell->empty() && !cell->style); };
        if (absent(x) || absent(y)) return absent(x) == absent(y);
        const auto slice = [](const Sheet& sheet, std::size_t begin, std::size_t end) { return std::string_view(sheet.text()).substr(begin, end - begin); };
        if (x->style != y->style || !x->formula_end != !y->formula_end) return false;
        if (x->formula_end) return slice(a, x->formula_begin, x->formula_end) == slice(b, y->formula_begin, y->formula_end);
        return x->type == y->type && slice(a, x->open_end, x->end) == slice(b, y->open_end, y->end);
    }

    bool restore_cells(const Workbook& was, int was_index, const Workbook& now, int now_index, int here) {
        std::string error;
        const auto* before = was.sheet(was_index, &error);
        const auto* after = now.sheet(now_index, &error);
        if (!before || !after) fail(error);
        const auto& current = sheet(here);
        std::set<CellAt> places;
        for (const auto& cell : before->cells()) if (!same_input(*before, &cell, *after, after->find(cell.at))) places.insert(cell.at);
        for (const auto& cell : after->cells()) if (!same_input(*before, before->find(cell.at), *after, &cell)) places.insert(cell.at);
        for (const auto at : places) {
            if (!same_input(*after, after->find(at), current, current.find(at))) fail(kChangedAgain);
            const auto* cell = before->find(at);
            changes_[here][at].raw = cell ? original_cell(was, *before, *cell) : std::string{};
        }
        return !places.empty();
    }

    // 列宽和行高:那次修改动过、之后没再变过的换回去。
    void restore_sizes(const Sheet& before, const Sheet& after, int here) {
        const auto was = sheet_sizes(before);
        const auto now = sheet_sizes(after);
        const auto current = sheet_sizes(sheet(here));
        const auto restore = [](const std::map<int, SheetSize>& old, const std::map<int, SheetSize>& mine, const std::map<int, SheetSize>& latest) {
            const auto at = [](const std::map<int, SheetSize>& sizes, int number) {
                const auto found = sizes.find(number);
                return found == sizes.end() ? SheetSize{} : found->second;
            };
            std::map<int, SheetSize> out;
            for (const auto* sizes : {&old, &mine}) {
                for (const auto& [number, size] : *sizes) {
                    if (at(old, number) == at(mine, number)) continue;
                    if (at(latest, number) != at(mine, number)) fail(kChangedAgain);
                    out[number] = at(old, number);
                }
            }
            return out;
        };
        SheetSizes out{restore(was.columns, now.columns, current.columns), restore(was.rows, now.rows, current.rows)};
        if (!out.columns.empty() || !out.rows.empty()) sizes_[here] = std::move(out);
    }

    // 一格原来的整个元素。公式不带结果,要按现在的内容重算。
    std::string original_cell(const Workbook& book, const Sheet& source, const SheetCell& cell) const {
        XmlTag tag;
        XmlScanner(source.text(), cell.begin).next(tag);
        const auto name = source.prefix() + "c";
        std::string out = "<" + name + " r=\"" + cell_name(cell.at) + "\"";
        for (const auto* key : {"s", "cm", "ph", "t", "vm"}) {
            const bool of_result = *key == 't' || *key == 'v';
            if (tag.has(key) && !(cell.formula_end && of_result)) out += " " + std::string(key) + "=\"" + std::string(tag.raw(key)) + "\"";
        }
        if (!cell.formula_end) return cell.open_end == cell.end ? out + "/>" : out + ">" + source.text().substr(cell.open_end, cell.end - cell.open_end);
        auto formula = source.text().substr(cell.formula_begin, cell.formula_end - cell.formula_begin);
        if (cell.formula == SheetCell::Formula::Shared && source.raw_formula(cell).empty()) { // 首格可能已经换过,写成自己的公式
            const auto* master = book.shared_master(source, cell);
            const auto text = master ? moved_formula(xml_unescape(source.raw_formula(*master)), cell.at.row - master->at.row, cell.at.column - master->at.column)
                                     : std::nullopt;
            if (!text) fail(kChangedAgain);
            formula = "<" + source.prefix() + "f>" + xml_escape_text(*text) + "</" + source.prefix() + "f>";
        }
        return out + ">" + formula + "</" + name + ">";
    }

    // 单元格里写的是格式和共享文字的序号。那两张表之后只在末尾加过东西,序号才还指着原来的内容。
    void require_same_tables(const Package& before, const Workbook& was) const {
        const auto part = [](const Package& package, const Workbook& book, const char* kind) { return parsed_part(package, related_part(package, book.part(), kind)); };
        const auto starts_with = [](const std::optional<XmlDocument>& old, const std::optional<XmlDocument>& now, const char* list) {
            const int from = old ? (*list ? old->child(0, list) : 0) : -1;
            if (from < 0) return true;
            const int to = now ? (*list ? now->child(0, list) : 0) : -1;
            const auto& known = old->node(from).children;
            if (known.empty()) return true;
            if (to < 0 || now->node(to).children.size() < known.size()) return false;
            for (std::size_t i = 0; i < known.size(); ++i) if (node_xml(*old, known[i]) != node_xml(*now, now->node(to).children[i])) return false;
            return true;
        };
        const auto old_styles = part(before, was, "styles");
        const auto styles = part(package_, *workbook_, "styles");
        for (const auto* list : {"numFmts", "fonts", "fills", "borders", "cellXfs"}) if (!starts_with(old_styles, styles, list)) fail(kChangedAgain);
        if (!starts_with(part(before, was, "sharedStrings"), part(package_, *workbook_, "sharedStrings"), "")) fail(kChangedAgain);
    }

    // ---- 能不能改 ----

    struct Guard {
        std::vector<CellRange> merged;
        std::vector<CellRange> arrays;  // 占好几格的数组公式和模拟运算表
        bool is_protected = false;
    };

    const Guard& guard(int index) {
        const auto known = guards_.find(index);
        if (known != guards_.end()) return known->second;
        const auto& source = sheet(index);
        Guard out;
        out.merged = source.merged();
        for (const auto& cell : source.cells()) {
            if (cell.formula != SheetCell::Formula::Array && cell.formula != SheetCell::Formula::DataTable) continue;
            const auto area = source.output(cell);
            if (!area.single()) out.arrays.push_back(area);
        }
        const auto& doc = source.frame();
        const int protection = doc.child(doc.root(), "sheetProtection");
        const auto on = protection < 0 ? std::string{} : doc.node(protection).value("sheet");
        out.is_protected = on == "1" || on == "true";
        return guards_.emplace(index, std::move(out)).first->second;
    }

    void check_writable(int index, CellAt at, const CellRange& whole) {
        const auto& rules = guard(index);
        if (rules.is_protected && workbook_->styles().locked(style_of(index, at))) {
            fail(address(index, at) + " is locked because the sheet is protected; unprotect the sheet in Excel first");
        }
        for (const auto& area : rules.arrays) {
            if (area.contains(at) && !(whole.contains(area.first) && whole.contains(area.last))) {
                fail(address(index, at) + " belongs to an array formula in " + range_name(area) + " and cannot be changed on its own");
            }
        }
        for (const auto& pivot : workbook_->pivots()) {
            if (pivot.sheet == index && pivot.range.contains(at)) fail(address(index, at) + " belongs to a pivot table; change its source data instead");
        }
        if (const auto* table = workbook_->table_at(index, at); table && at.row > table->range.last.row - table->totals_rows) {
            fail(address(index, at) + " is in the totals row of table " + table->name + "; change it in Excel");
        }
    }

    // ---- 指令 ----

    Done set_cells(const json& edit) {
        const int index = sheet_param(edit);
        const auto start_text = text_param(edit, "cell");
        const auto start = parse_cell(start_text);
        if (!start) fail("\"" + start_text + "\" is not a cell address such as B2");
        if (!present(edit, "values")) fail("values is missing");
        auto rows = edit.at("values");
        if (!rows.is_array()) rows = json::array({json::array({rows})});
        else if (std::none_of(rows.begin(), rows.end(), [](const json& row) { return row.is_array(); })) rows = json::array({rows});
        const bool typed = flag_param(edit, "typed").value_or(false);

        CellRange whole{*start, *start};
        long long count = 0;
        for (std::size_t r = 0; r < rows.size(); ++r) {
            if (!rows[r].is_array()) fail("values must be a list of rows, each a list of cell values");
            if (rows[r].empty()) continue;
            count += static_cast<long long>(rows[r].size());
            whole.last.row = std::max(whole.last.row, start->row + static_cast<int>(r));
            whole.last.column = std::max(whole.last.column, start->column + static_cast<int>(rows[r].size()) - 1);
        }
        if (!count) fail("values is empty");
        if (count > kMaxCells) fail("too many cells in one edit; split it up");
        if (whole.last.row > kMaxRow || whole.last.column > kMaxColumn) fail("the values do not fit on the sheet");
        for (std::size_t r = 0; r < rows.size(); ++r) {
            for (std::size_t c = 0; c < rows[r].size(); ++c) {
                const auto& item = rows[r][c];
                const CellAt at{start->row + static_cast<int>(r), start->column + static_cast<int>(c)};
                if (item.is_object() || item.is_array()) fail(address(index, at) + ": a cell value must be text, a number, true, false or null");
                write(index, at, read_value(index, at, item, typed), whole);
            }
        }
        touch(index, whole);
        return sheet_info(index).name + "!" + range_name(whole) + ": " + std::to_string(count) + (count == 1 ? " cell set" : " cells set");
    }

    CellValue read_value(int index, CellAt at, const json& item, bool typed) {
        const bool date1904 = workbook_->date1904();
        if (!typed || !item.is_string()) return value_from_json(item, date1904);
        const auto text = item.get<std::string>();
        // 「文本」格式的格子里打什么就是什么。
        if (!text.empty() && workbook_->styles().number_format(style_of(index, at)) == "@") return CellValue::of_text(text);
        return value_from_typing(text, date1904);
    }

    void write(int index, CellAt at, CellValue value, const CellRange& whole) {
        check_writable(index, at, whole);
        for (const auto& area : guard(index).merged) {
            if (!area.contains(at) || area.first == at) continue;
            if (value.kind == CellValue::Kind::Blank) return; // 盖住的格子本来就是空的
            fail(address(index, at) + " is inside the merged cells " + range_name(area) + "; write to " + cell_name(area.first) + " instead");
        }
        CellFormat extra;
        if (value.kind == CellValue::Kind::Text) {
            std::size_t length = 0;
            for (const char c : value.text) length += (static_cast<unsigned char>(c) & 0xC0) != 0x80;
            if (length > kMaxTextLength) fail(address(index, at) + ": a cell holds at most 32767 characters");
            value.text.erase(std::remove(value.text.begin(), value.text.end(), '\r'), value.text.end());
            if (value.text.find('\n') != std::string::npos) extra.wrap = true;
        }
        if (value.kind == CellValue::Kind::Formula) value.text = checked_formula(value.text, index, at);
        if (const auto* table = workbook_->table_at(index, at); table && at.row < table->range.first.row + table->header_rows) {
            value = header_value(*table, at, std::move(value));
        }
        const int style = style_of(index, at);
        if (value.kind == CellValue::Kind::Number && value.shape != CellValue::Shape::Plain && workbook_->styles().number_format(style) == "General") {
            extra.number_format = shape_format(value.shape);
        }
        auto& change = changes_[index][at];
        if (!extra.empty()) change.style = styled(style, extra);
        change.value = std::move(value);
    }

    static std::string shape_format(CellValue::Shape shape) {
        switch (shape) {
        case CellValue::Shape::Date: return "yyyy-mm-dd";
        case CellValue::Shape::DateTime: return "yyyy-mm-dd hh:mm";
        case CellValue::Shape::Time: return "h:mm";
        case CellValue::Shape::Percent: return "0%";
        case CellValue::Shape::PercentCents: return "0.00%";
        case CellValue::Shape::Thousands: return "#,##0";
        case CellValue::Shape::ThousandsCents: return "#,##0.00";
        case CellValue::Shape::Plain: break;
        }
        return "General";
    }

    std::string checked_formula(const std::string& text, int index, CellAt at) const {
        const auto where = address(index, at) + ": ";
        std::string error;
        const auto formula = parse_formula(text, &error);
        if (!formula) fail(where + "the formula cannot be read (" + error + ")");
        if (const auto problem = argument_problem(formula->root); !problem.empty()) fail(where + problem);
        for (const auto& ref : formula->refs) {
            if (!ref.workbook.empty()) {
                const auto number = ref.workbook.find_first_not_of("0123456789") == std::string::npos ? std::stoi(ref.workbook.substr(0, 6)) : 0;
                if (number < 1 || number > workbook_->external_count()) fail(where + "links to other workbooks have to be added in Excel");
                continue;
            }
            for (const auto& name : {ref.sheet, ref.last_sheet}) {
                if (!name.empty() && workbook_->find_sheet(name) < 0) fail(where + "there is no sheet \"" + name + "\"");
            }
            const int target = ref.sheet.empty() ? index : workbook_->find_sheet(ref.sheet);
            if (target == index && ref.range.contains(at)) fail(where + "the formula refers to its own cell");
        }
        check_tables(*workbook_, formula->root, {index, at});
        if (formula->root.kind == FormulaNode::Kind::Function && spilling_functions().count(formula->root.text)) {
            fail(where + formula->root.text + " fills several cells, which has to be entered in Excel; use a formula with a single result");
        }
        const auto* table = workbook_->table_at(index, at);
        auto out = stored_formula(text, table ? table->name : std::string{});
        if (out.size() > kMaxFormulaLength) fail(where + "the formula is longer than 8192 characters");
        return out;
    }

    // 表格的标题行:文字与列名必须一致,否则 Excel 打开时要修复。
    CellValue header_value(const WorkbookTable& table, CellAt at, CellValue value) {
        if (value.kind == CellValue::Kind::Number) value = CellValue::of_text(shown_number(value.number));
        const auto where = address(table.sheet, at) + " is a column heading of table " + table.name;
        if (value.kind != CellValue::Kind::Text || value.text.empty()) fail(where + " and must be text");
        const auto column = static_cast<std::size_t>(at.column - table.range.first.column);
        if (column >= table.columns.size()) fail(where + ", which is damaged");
        auto& names = columns_.emplace(table.part, table.columns).first->second;
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (i != column && same_name(names[i], value.text)) fail(where + " and \"" + value.text + "\" is already used by another column");
        }
        if (names[column] != value.text) {
            if (is_column_used(table.columns[column])) fail(where + " that formulas refer to by name; rename it in Excel");
            names[column] = value.text;
        }
        return value;
    }

    bool is_column_used(const std::string& column) const {
        const auto uses = [&column](std::string_view formula) {
            return formula.find('[') != std::string_view::npos && formula.find(xml_escape_text(column)) != std::string_view::npos;
        };
        for (const auto& name : workbook_->names()) if (uses(name.formula)) return true;
        for (const auto& table : workbook_->tables()) {
            const auto raw = package_.read(table.part);
            const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
            if (!doc) continue;
            for (const auto* kind : {"calculatedColumnFormula", "totalsRowFormula"}) {
                for (const int item : doc->descendants(0, kind)) if (uses(doc->inner(item))) return true;
            }
        }
        for (std::size_t i = 0; i < workbook_->sheets().size(); ++i) {
            if (!workbook_->sheets()[i].worksheet) continue;
            const auto& source = sheet(static_cast<int>(i));
            for (const auto& cell : source.cells()) if (cell.formula_end && uses(source.raw_formula(cell))) return true;
        }
        return false;
    }

    Done clear(const json& edit) {
        const int index = sheet_param(edit);
        const auto range = range_param(edit);
        std::set<CellAt> filled;
        for (const auto* cell : sheet(index).within(range)) if (!cell->empty()) filled.insert(cell->at);
        auto& changes = changes_[index];
        for (const auto& [at, change] : changes) if (change.value && range.contains(at)) filled.insert(at);
        for (const auto at : filled) {
            check_writable(index, at, range);
            if (const auto* table = workbook_->table_at(index, at); table && at.row < table->range.first.row + table->header_rows) {
                fail(address(index, at) + " is a column heading of table " + table->name + " and cannot be empty");
            }
            changes[at].value = CellValue{};
        }
        return sheet_info(index).name + "!" + range_name(range) + ": " + (filled.empty() ? "already empty" : "cleared " + std::to_string(filled.size()) + (filled.size() == 1 ? " cell" : " cells"));
    }

    Done format(const json& edit) {
        const int index = sheet_param(edit);
        auto range = range_param(edit);
        CellFormat style;
        style.bold = flag_param(edit, "bold");
        style.italic = flag_param(edit, "italic");
        style.underline = flag_param(edit, "underline");
        style.strike = flag_param(edit, "strike");
        style.wrap = flag_param(edit, "wrap");
        if (present(edit, "size")) {
            style.size = number_param(edit, "size");
            if (*style.size < 1 || *style.size > 409) fail("size must be between 1 and 409 points");
        }
        if (present(edit, "color")) style.color = color_param(edit, "color");
        if (present(edit, "fill")) style.fill = text_param(edit, "fill") == "none" ? std::string{} : color_param(edit, "fill");
        if (present(edit, "font")) style.font = text_param(edit, "font");
        if (present(edit, "align")) {
            style.align = text_param(edit, "align");
            if (*style.align != "left" && *style.align != "center" && *style.align != "right" && *style.align != "general") {
                fail("align must be left, center, right or general");
            }
        }
        if (present(edit, "number_format")) {
            auto code = text_param(edit, "number_format");
            if (const auto problem = number_format_problem(code); !problem.empty()) fail(problem);
            style.number_format = std::move(code);
        }
        if (style.empty()) fail("format needs at least one of bold, italic, underline, strike, size, color, fill, font, align, wrap, number_format");
        if (guard(index).is_protected) fail("the sheet \"" + sheet_info(index).name + "\" is protected; unprotect it in Excel first");
        // 整行整列只改到有内容的地方为止。
        const auto used = sheet(index).used();
        if (range.last.row == kMaxRow) range.last.row = std::max(range.first.row, used ? used->last.row : 1);
        if (range.last.column == kMaxColumn) range.last.column = std::max(range.first.column, used ? used->last.column : 1);
        if (range.size() > kMaxCells) fail("the range is too large; format a smaller one");
        for (int row = range.first.row; row <= range.last.row; ++row) {
            for (int column = range.first.column; column <= range.last.column; ++column) {
                changes_[index][{row, column}].style = styled(style_of(index, {row, column}), style);
            }
        }
        return sheet_info(index).name + "!" + range_name(range) + ": formatted";
    }

    Done resize(const json& edit) {
        const int index = sheet_param(edit);
        auto range = range_param(edit);
        const bool columns = present(edit, "width");
        if (columns == present(edit, "height")) fail("resize needs either width or height");
        const double size = number_param(edit, columns ? "width" : "height");
        if (columns && !(size > 0 && size <= 255)) fail("width must be more than 0 and at most 255 characters");
        if (!columns && !(size > 0 && size <= 409.5)) fail("height must be more than 0 and at most 409.5 points");
        if (guard(index).is_protected) fail("the sheet \"" + sheet_info(index).name + "\" is protected; unprotect it in Excel first");
        const auto used = sheet(index).used();
        if (range.last.row == kMaxRow) range.last.row = std::max(range.first.row, used ? used->last.row : 1);
        if (!columns && range.last.row - range.first.row >= kMaxCells) fail("too many rows in one edit; split it up");
        const SheetSize wanted{exact_number(size), "1"};
        auto& sizes = columns ? sizes_[index].columns : sizes_[index].rows;
        const int last = columns ? range.last.column : range.last.row;
        for (int at = columns ? range.first.column : range.first.row; at <= last; ++at) sizes[at] = wanted;
        const auto name = [columns](CellAt at) { return columns ? column_name(at.column) : std::to_string(at.row); };
        return sheet_info(index).name + "!" + name(range.first) + ":" + name(range.last) + (columns ? ": column width " : ": row height ") + wanted.value;
    }

    int style_of(int index, CellAt at) const {
        const auto changes = changes_.find(index);
        if (changes != changes_.end()) {
            const auto change = changes->second.find(at);
            if (change != changes->second.end() && change->second.style) return *change->second.style;
        }
        const auto& source = sheet(index);
        if (const auto* cell = source.find(at)) return cell->style;
        const auto row = std::lower_bound(source.rows().begin(), source.rows().end(), at.row, [](const SheetRow& item, int wanted) { return item.number < wanted; });
        if (row != source.rows().end() && row->number == at.row && row->style) return row->style;
        return source.column_style(at.column);
    }

    int styled(int style, const CellFormat& change) {
        const auto out = workbook_->styles().with_format(style, change);
        if (!out) fail("the cell formats of this workbook cannot be read");
        return *out;
    }

    void touch(int index, const CellRange& range) { touched_.push_back({index, range}); }

    // ---- 收尾 ----

    // 写进去的与原来一样的不算改动,免得白白让一串公式重算。
    void drop_unchanged() {
        for (auto& [index, changes] : changes_) {
            const auto& source = sheet(index);
            for (auto it = changes.begin(); it != changes.end();) {
                auto& change = it->second;
                if (change.raw) {
                    ++it;
                    continue;
                }
                const auto* cell = source.find(it->first);
                if (change.value) {
                    const auto& value = *change.value;
                    bool same = false;
                    if (!cell || cell->empty()) same = value.kind == CellValue::Kind::Blank;
                    else if (cell->formula_end) {
                        same = value.kind == CellValue::Kind::Formula && cell->formula == SheetCell::Formula::Plain &&
                               xml_unescape(source.raw_formula(*cell)) == value.text;
                    } else same = value == workbook_->value(source, *cell);
                    if (same) change.value.reset();
                }
                if (change.style && *change.style == (cell ? cell->style : -1)) change.style.reset();
                it = change.empty() ? changes.erase(it) : std::next(it);
            }
        }
    }

    std::vector<SheetCellAt> changed_cells() const {
        std::vector<SheetCellAt> out;
        for (const auto& [index, changes] : changes_) {
            for (const auto& [at, change] : changes) if (change.new_content()) out.push_back({index, at});
        }
        return out;
    }

    // 共享公式只有首格写着原文。首格被改时把原文交给这组里剩下的第一格。返回有没有公式增删。
    bool hand_over_shared_formulas() {
        bool out = false;
        for (auto& [index, changes] : changes_) {
            const auto& source = sheet(index);
            std::set<const SheetCell*> orphaned;
            for (const auto& [at, change] : changes) {
                const auto* cell = source.find(at);
                if (change.raw) { // 撤销:同一组里换过首格的也在一起换回来
                    if ((cell && cell->formula_end) || change.raw->find("<" + source.prefix() + "f") != std::string::npos) out = true;
                    continue;
                }
                if (!change.value) continue;
                if (change.value->kind == CellValue::Kind::Formula || (cell && cell->formula_end)) out = true;
                if (cell && cell->formula == SheetCell::Formula::Shared && !source.raw_formula(*cell).empty()) orphaned.insert(cell);
            }
            if (orphaned.empty()) continue;
            std::map<const SheetCell*, std::vector<const SheetCell*>> left;
            for (const auto& cell : source.cells()) {
                if (cell.formula != SheetCell::Formula::Shared) continue;
                const auto change = changes.find(cell.at);
                if (change != changes.end() && change->second.new_content()) continue;
                const auto* master = workbook_->shared_master(source, cell);
                if (master && master != &cell && orphaned.count(master)) left[master].push_back(&cell);
            }
            for (const auto& [master, cells] : left) {
                const auto* heir = cells.front();
                const auto text = moved_formula(xml_unescape(source.raw_formula(*master)), heir->at.row - master->at.row, heir->at.column - master->at.column);
                if (!text) fail(address(index, master->at) + " starts a group of shared formulas that cannot be read; change it in Excel");
                CellRange area{heir->at, heir->at};
                for (const auto* cell : cells) {
                    area.first.column = std::min(area.first.column, cell->at.column);
                    area.last.column = std::max(area.last.column, cell->at.column);
                    area.last.row = std::max(area.last.row, cell->at.row);
                }
                const auto name = source.prefix() + "f";
                changes[heir->at].formula = "<" + name + " t=\"shared\" ref=\"" + range_name(area) + "\" si=\"" + std::to_string(master->shared) + "\">" +
                                            xml_escape_text(*text) + "</" + name + ">";
            }
        }
        return out;
    }

    // 能算的写上新结果,算不了的去掉旧结果。返回受影响而又没算出来的。
    std::vector<SheetCellAt> recalculate(const std::vector<SheetCellAt>& changed, const std::vector<SheetCellAt>& stale) {
        std::vector<std::pair<SheetCellAt, CellValue>> results;
        std::vector<SheetCellAt> left;
        {
            FormulaCalculator calculator(*workbook_, changes_, stale); // 算的时候 changes_ 不能动
            for (const auto& cell : changed) if (auto value = calculator.result(cell)) results.push_back({cell, std::move(*value)});
            for (const auto& cell : stale) {
                if (auto value = calculator.result(cell)) results.push_back({cell, std::move(*value)});
                else left.push_back(cell);
            }
        }
        for (const auto& cell : left) drop_result(cell);
        for (auto& [at, value] : results) {
            const auto& source = sheet(at.sheet);
            const auto* cell = source.find(at.at);
            const auto known = changes_[at.sheet].find(at.at);
            const bool own = known != changes_[at.sheet].end() && known->second.new_content();
            if (!own && cell && workbook_->value(source, *cell) == value) continue; // 与原来的结果一样
            if (!own) recalculated_.push_back(at);
            changes_[at.sheet][at.at].result = std::move(value);
        }
        return left;
    }

    void drop_result(const SheetCellAt& at) {
        const auto& source = sheet(at.sheet);
        const auto* cell = source.find(at.at);
        const auto area = source.output(*cell);
        for (const auto* item : source.within(area)) {
            if (!item->value_end) continue;
            auto& change = changes_[at.sheet][item->at];
            if (!change.new_content()) change.result = CellValue{};
        }
    }

    void recalculate_on_load() {
        const auto raw = package_.read(workbook_->part());
        const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
        if (!doc) fail("the workbook cannot be read");
        XmlEdit edit;
        if (const int calc = doc->child(0, "calcPr"); calc >= 0) {
            edit = set_attribute_edit(doc->node(calc), "fullCalcOnLoad", "1");
        } else {
            // calcPr 必须排在这些后面;别的元素(包括不认识的)都不能当参照。
            static const std::set<std::string_view> kBefore{"sheets", "functionGroups", "externalReferences", "definedNames"};
            std::size_t place = doc->node(0).close_begin;
            std::string prefix;
            for (const int child : doc->node(0).children) {
                const auto& node = doc->node(child);
                if (!kBefore.count(node.local)) continue;
                place = node.end;
                prefix = std::string(node.name.substr(0, node.name.size() - node.local.size()));
            }
            edit = {place, place, "<" + prefix + "calcPr fullCalcOnLoad=\"1\"/>"};
        }
        if (auto next = apply_xml_edits(*raw, {edit})) package_.write(workbook_->part(), std::move(*next));
    }

    void remove_calculation_chain() {
        for (const auto& link : package_.relationships(workbook_->part())) {
            constexpr std::string_view kKind = "/calcChain";
            if (link.external || link.type.size() < kKind.size() || link.type.compare(link.type.size() - kKind.size(), kKind.size(), kKind) != 0) continue;
            remove_relationships(package_, workbook_->part(), {link.id});
            if (package_.has(link.target)) remove_part(package_, link.target);
        }
    }

    void rename_table_columns() {
        for (const auto& [part, names] : columns_) {
            const auto raw = package_.read(part);
            const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
            if (!doc) fail("a table of this workbook cannot be read");
            const auto items = doc->children(doc->child(0, "tableColumns"), "tableColumn");
            std::vector<XmlEdit> edits;
            for (std::size_t i = 0; i < items.size() && i < names.size(); ++i) {
                const auto& node = doc->node(items[i]);
                if (decode_cell_text(node.value("name")) == names[i]) continue;
                auto stored = encode_cell_text(names[i]);
                for (auto at = stored.find('\n'); at != std::string::npos; at = stored.find('\n', at)) stored.replace(at, 1, "_x000a_");
                edits.push_back(set_attribute_edit(node, "name", stored));
            }
            if (edits.empty()) continue;
            if (auto next = apply_xml_edits(*raw, std::move(edits))) package_.write(part, std::move(*next));
        }
    }

    void write_styles() {
        const auto& styles = workbook_->styles();
        if (!styles.changed()) return;
        constexpr const char* kType = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles";
        for (const auto& link : package_.relationships(workbook_->part())) {
            if (!link.external && link.type.size() > 7 && link.type.compare(link.type.size() - 7, 7, "/styles") == 0) {
                package_.write(link.target, styles.text());
                return;
            }
        }
        const std::string part = "xl/styles.xml";
        package_.write(part, styles.text());
        add_content_type(package_, part, "application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml");
        add_relationship(package_, workbook_->part(), kType, part);
    }

    void report_stale(const std::vector<SheetCellAt>& cells, DocumentEditResult& result) const {
        if (cells.empty()) return;
        std::map<int, std::vector<CellAt>> by_sheet;
        for (const auto& cell : cells) by_sheet[cell.sheet].push_back(cell.at);
        std::string where;
        for (const auto& [index, list] : by_sheet) where += (where.empty() ? "" : "; ") + sheet_info(index).name + "!" + summarized_cells(list, 8);
        result.warnings.push_back(std::to_string(cells.size()) + (cells.size() == 1 ? " formula depends" : " formulas depend") +
                                  " on what changed and will be calculated when the file is opened in Excel: " + where);
    }

    std::string report() const {
        if (touched_.empty()) return {};
        std::string error;
        const auto now = Workbook::load(package_, &error);
        if (!now) fail(error);
        std::string out;
        for (const auto& area : touched_) {
            if (out.size() > kMaxReportBytes) return out + "(more changed cells are not listed)\n";
            if (!now->sheet(area.sheet, &error)) fail(error);
            out += "Sheet \"" + sheet_info(area.sheet).name + "\"\n" + describe_cells(*now, area.sheet, area.range, kMaxReportBytes);
        }
        return out + recalculated(*now);
    }

    // 别处跟着变了的公式,带上新结果。
    std::string recalculated(const Workbook& now) const {
        if (recalculated_.empty()) return {};
        const auto count = recalculated_.size();
        std::string out = std::to_string(count) + (count == 1 ? " formula was" : " formulas were") + " recalculated:";
        for (std::size_t i = 0; i < count; ++i) {
            if (i == kMaxListedResults) return out + "; and " + std::to_string(count - i) + " more\n";
            const auto& at = recalculated_[i];
            const auto* source = now.sheet(at.sheet);
            const auto* cell = source ? source->find(at.at) : nullptr;
            if (!cell) continue;
            out += (i ? "; " : " ") + address(at.sheet, at.at) + " = " + described_value(now.value(*source, *cell), now.date1904(), now.styles().number_format(cell->style));
        }
        return out + "\n";
    }

    Package& package_;
    std::unique_ptr<Workbook> workbook_;
    std::map<int, CellChanges> changes_;
    std::map<int, SheetSizes> sizes_;
    std::map<int, Guard> guards_;
    std::map<std::string, std::vector<std::string>> columns_; // 表格部件 → 改过之后的列名
    std::vector<SheetRange> touched_;
    std::vector<SheetCellAt> recalculated_;                   // 结果变了的别处的公式
};

} // namespace

DocumentEditResult apply_sheet_edits(ooxml::Package& package, const json& edits) {
    DocumentEditResult result;
    if (!edits.is_array() || edits.empty()) {
        result.error = "edits must be a non-empty list";
        return result;
    }
    std::size_t at = edits.size();
    try {
        SheetEditor editor(package);
        for (at = 0; at < edits.size(); ++at) result.done.push_back(editor.run(edits[at]));
        editor.finish(result);
    } catch (const EditError& problem) {
        result.error = (at < edits.size() ? "edit " + std::to_string(at + 1) + ": " : std::string{}) + problem.message;
        return result;
    }
    result.ok = true;
    return result;
}

std::vector<std::string> restore_sheet_edits(ooxml::Package& package, const ooxml::Package& before, const ooxml::Package& after) {
    return SheetEditor(package).restore(before, after);
}

json sheet_edit_schema() {
    const auto field = [](const char* type, const char* description) { return json{{"type", type}, {"description", description}}; };
    const auto plain = [](const char* type) { return json{{"type", type}}; };
    json properties = json::object();
    properties["action"] = {{"type", "string"}, {"enum", {"set_cells", "clear", "format", "resize"}}};
    properties["sheet"] = field("string", "Sheet name.");
    properties["cell"] = field("string", "set_cells: the top-left cell, such as B2.");
    properties["values"] = {{"type", "array"}, {"items", plain("array")}, {"description", "set_cells: rows of values. Numbers, true and false keep their type, null empties "
        "a cell, \"=SUM(B2:B9)\" is a formula, \"2026-12-22\" or \"2026-12-22 13:45\" a date. Other text is stored as text; start it with ' when it looks like a formula or date."}};
    properties["range"] = field("string", "clear, format, resize: such as B2:D9, C:C or 3:3.");
    for (const auto* name : {"bold", "italic", "underline", "strike", "wrap"}) properties[name] = plain("boolean");
    properties["size"] = field("number", "Points.");
    properties["color"] = field("string", "Text color, #RRGGBB.");
    properties["fill"] = field("string", "Background, #RRGGBB or none.");
    properties["font"] = plain("string");
    properties["align"] = {{"type", "string"}, {"enum", {"left", "center", "right", "general"}}};
    properties["width"] = field("number", "resize: column width in characters.");
    properties["height"] = field("number", "resize: row height in points.");
    properties["number_format"] = field("string", "Excel format code, such as 0.0% or yyyy-mm-dd.");
    json item = plain("object");
    item["properties"] = std::move(properties);
    item["required"] = json::array({"action"});
    json schema = plain("array");
    schema["minItems"] = 1;
    schema["items"] = std::move(item);
    return schema;
}

} // namespace acecode::documents
