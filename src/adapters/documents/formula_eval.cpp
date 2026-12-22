#include "formula_eval.hpp"

#include "calc_cells.hpp"
#include "formula_rules.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace acecode::documents {
namespace {

using namespace calc;
using Kind = FormulaNode::Kind;
using Value = CellValue::Kind;
using Args = std::vector<FormulaNode>;

constexpr long long kMaxSteps = 60000000;      // 大约一秒;超过的都留给 Excel
constexpr std::size_t kMaxText = 32767;
constexpr std::size_t kMaxLookupText = 255;

// 算到一半的结果:一个值,或者一片还没取值的区域。
struct Operand {
    CellValue value;
    std::optional<SheetRange> area;
};

int row_count(const CellRange& range) { return range.last.row - range.first.row + 1; }
int column_count(const CellRange& range) { return range.last.column - range.first.column + 1; }

bool scalar_operator(const FormulaNode& node) {
    static constexpr std::string_view kSigns = "+-*/^&=<>";
    return node.kind == Kind::Binary && !node.text.empty() && kSigns.find(node.text[0]) != std::string_view::npos;
}

double power(double base, double exponent) {
    if (base == 0) {
        if (exponent == 0) throw ExcelError{"#NUM!"};
        if (exponent < 0) throw ExcelError{"#DIV/0!"};
        return 0;
    }
    if (exponent == std::trunc(exponent) && std::fabs(exponent) < 1e9) { // Excel 也是反复平方,最后一位才对得上
        double out = 1;
        double square = base;
        for (auto left = static_cast<long long>(std::fabs(exponent)); left; left >>= 1) {
            if (left & 1) out *= square;
            square *= square;
        }
        return exponent < 0 ? 1 / out : out;
    }
    if (base < 0) throw Unsupported{};
    return exponent == 0.5 ? std::sqrt(base) : std::exp(exponent * std::log(base));
}

// 一格公式的计算。
class Evaluator {
public:
    Evaluator(const Workbook& workbook, CalcCells& cells, long long& steps, const PendingFormula& formula)
        : workbook_(workbook), cells_(cells), steps_(steps), at_(formula.at), rows_(formula.rows), columns_(formula.columns) {}

    CellValue run(const FormulaNode& root) {
        auto out = scalar_operator(root) ? binary(root, !root.grouped) : scalar(eval(root));
        if (out.kind == Value::Blank) return CellValue::of_number(0);
        if (out.kind == Value::Text && out.text.size() > kMaxText) throw Unsupported{};
        return out;
    }

private:
    void spend(long long count) {
        steps_ += count;
        if (steps_ > kMaxSteps) throw Unsupported{};
    }

    // ---- 取值 ----

    const CellValue& value_of(const CalcCell& cell) {
        if (cell.pending < 0) return cell.value;
        const auto& formula = cells_.pending(cell.pending);
        if (formula.state != PendingFormula::State::Done) throw Unsupported{};
        return formula.result;
    }

    CellValue value_at(int sheet, CellAt at) {
        spend(1);
        if (cells_.blocked({sheet, {at, at}})) throw Unsupported{};
        const auto* cell = cells_.column(sheet, at.column).find(at.row);
        return cell ? value_of(*cell) : CellValue{};
    }

    // 区域里有内容的格子,一行一行从左到右。
    class Scan {
    public:
        Scan(Evaluator& owner, const SheetRange& area) : owner_(owner), range_(area.range) {
            if (owner.cells_.blocked(area)) throw Unsupported{};
            const int last = std::min(range_.last.column, owner.cells_.last_column(area.sheet));
            for (int c = range_.first.column; c <= last; ++c) {
                const auto& cells = owner.cells_.column(area.sheet, c).cells;
                columns_.push_back({&cells, static_cast<std::size_t>(std::lower_bound(cells.begin(), cells.end(), range_.first.row, [](const CalcCell& cell, int row) { return cell.row < row; }) - cells.begin())});
            }
            turn_ = columns_.size();
        }
        // 下一格的内容,没有了是空。
        const CellValue* next() {
            while (true) {
                for (; turn_ < columns_.size(); ++turn_) {
                    auto& column = columns_[turn_];
                    if (column.next >= column.cells->size() || (*column.cells)[column.next].row != row_) continue;
                    at_ = {row_, range_.first.column + static_cast<int>(turn_++)};
                    return &owner_.value_of((*column.cells)[column.next++]);
                }
                row_ = range_.last.row + 1;
                for (const auto& column : columns_) if (column.next < column.cells->size()) row_ = std::min(row_, (*column.cells)[column.next].row);
                if (row_ > range_.last.row) return nullptr;
                owner_.spend(static_cast<long long>(columns_.size()));
                turn_ = 0;
            }
        }
        CellAt at() const { return at_; }

    private:
        struct Column {
            const std::vector<CalcCell>* cells;
            std::size_t next;
        };
        Evaluator& owner_;
        CellRange range_;
        std::vector<Column> columns_;
        std::size_t turn_ = 0;
        int row_ = 0;
        CellAt at_;
    };

    // 要一个值的地方。遇到一片区域时取与公式同行或同列的那一格。
    CellValue scalar(const Operand& item) {
        auto out = item.value;
        if (item.area) {
            const auto& range = item.area->range;
            CellAt at = range.first;
            if (!range.single()) {
                if (column_count(range) == 1) at.row = at_.at.row;
                else if (row_count(range) == 1) at.column = at_.at.column;
                else throw ExcelError{"#VALUE!"};
                if (!range.contains(at)) throw ExcelError{"#VALUE!"};
            }
            out = value_at(item.area->sheet, at);
        }
        if (out.kind == Value::Error) throw ExcelError{out.text};
        return out;
    }
    CellValue one(const FormulaNode& node) { return scalar(eval(node)); }
    double number(const FormulaNode& node) { return as_number(one(node)); }
    double number(const Args& args, std::size_t index, double missing) { return index < args.size() ? number(args[index]) : missing; }
    std::string text(const FormulaNode& node) { return as_text(one(node)); }

    SheetRange area(const FormulaNode& node) {
        const auto item = eval(node);
        if (!item.area) throw Unsupported{};
        return *item.area;
    }

    // ---- 各种节点 ----

    Operand eval(const FormulaNode& node) {
        spend(1);
        switch (node.kind) {
        case Kind::Number:
            if (fifteen_digits(node.number) != node.number) throw Unsupported{}; // 写了超过 15 位
            return {CellValue::of_number(node.number), {}};
        case Kind::Text: return {CellValue::of_text(node.text), {}};
        case Kind::Bool: return {CellValue::of_bool(node.number != 0), {}};
        case Kind::Error: throw ExcelError{node.text};
        case Kind::Missing: return {};
        case Kind::Reference: return {{}, reference(node.ref)};
        case Kind::Name: return name(node);
        case Kind::Table: return {{}, table(node)};
        case Kind::Percent: return {CellValue::of_number(checked(number(node.children[0]) / 100)), {}};
        case Kind::Prefix:
            if (node.text == "-") return {CellValue::of_number(checked(-number(node.children[0]))), {}};
            return {one(node.children[0]), {}};
        case Kind::Binary:
            if (!scalar_operator(node)) throw Unsupported{};
            return {binary(node, false), {}};
        case Kind::Function: return function(node);
        default: throw Unsupported{};
        }
    }

    SheetRange reference(const FormulaRef& ref) {
        if (!ref.workbook.empty() || !ref.last_sheet.empty()) throw Unsupported{};
        const int sheet = ref.sheet.empty() ? at_.sheet : workbook_.find_sheet(ref.sheet);
        if (sheet < 0) throw Unsupported{};
        const auto range = moved_range(ref, rows_, columns_);
        if (!range) throw ExcelError{"#REF!"};
        return {sheet, *range};
    }

    // 名称只认写明的地址和常数。写的是算式时 Excel 按数组公式算,规则不一样。
    Operand name(const FormulaNode& node) {
        const auto* found = find_name(workbook_, node, at_.sheet);
        if (!found) {
            const auto* table = workbook_.find_table(node.text);
            if (!table) throw Unsupported{};
            return {{}, data_rows(*table)};
        }
        const auto formula = parse_formula(found->formula);
        if (!formula) throw Unsupported{};
        const auto& root = formula->root;
        if (root.kind == Kind::Reference && !root.ref.sheet.empty() && root.ref.last_sheet.empty() && root.ref.workbook.empty()) {
            const int sheet = workbook_.find_sheet(root.ref.sheet);
            if (sheet < 0) throw Unsupported{};
            return {{}, SheetRange{sheet, root.ref.range}};
        }
        if (root.kind == Kind::Number || root.kind == Kind::Text || root.kind == Kind::Bool) return eval(root);
        throw Unsupported{};
    }

    static SheetRange data_rows(const WorkbookTable& table) {
        auto range = table.range;
        range.first.row += table.header_rows;
        range.last.row -= table.totals_rows;
        if (range.first.row > range.last.row) throw Unsupported{};
        return {table.sheet, range};
    }

    SheetRange table(const FormulaNode& node) {
        const auto* table = node.text.empty() ? workbook_.table_at(at_.sheet, at_.at) : workbook_.find_table(node.text);
        if (!table) throw Unsupported{};
        std::string part;
        int first = -1;
        int last = -1;
        for (const auto& item : node.columns) {
            if (item == ":") continue;
            if (item.front() == '#') {
                if (!part.empty()) throw Unsupported{};
                part = item;
                continue;
            }
            const auto found = std::find_if(table->columns.begin(), table->columns.end(), [&item](const std::string& name) { return same_name(name, item); });
            if (found == table->columns.end()) throw Unsupported{};
            const int index = static_cast<int>(found - table->columns.begin());
            first = first < 0 ? index : std::min(first, index);
            last = std::max(last, index);
        }
        auto out = SheetRange{table->sheet, table->range};
        if (part.empty() || same_name(part, "#Data")) {
            out = data_rows(*table);
        } else if (same_name(part, "#This Row")) {
            out = data_rows(*table);
            if (at_.sheet != table->sheet || at_.at.row < out.range.first.row || at_.at.row > out.range.last.row) throw Unsupported{};
            out.range.first.row = out.range.last.row = at_.at.row;
        } else if (same_name(part, "#Headers") && table->header_rows == 1) {
            out.range.last.row = out.range.first.row;
        } else if (same_name(part, "#Totals") && table->totals_rows == 1) {
            out.range.first.row = out.range.last.row;
        } else if (!same_name(part, "#All")) {
            throw Unsupported{};
        }
        if (first >= 0) {
            out.range.last.column = out.range.first.column + last;
            out.range.first.column += first;
        }
        return out;
    }

    // A1+A2+A3… 可以很长,从里到外一步步算,不递归。outermost:整条公式最后做的就是这一步。
    CellValue binary(const FormulaNode& node, bool outermost) {
        std::vector<const FormulaNode*> chain;
        const auto* at = &node;
        for (; scalar_operator(*at); at = &at->children[0]) chain.push_back(at);
        auto left = one(*at);
        for (auto step = chain.rbegin(); step != chain.rend(); ++step) left = apply((*step)->text, left, (*step)->children[1], outermost && *step == &node);
        return left;
    }

    CellValue apply(const std::string& sign, const CellValue& left, const FormulaNode& other, bool outermost) {
        spend(1);
        if (sign == "&") {
            auto out = as_text(left);
            out += text(other);
            if (out.size() > kMaxText) throw Unsupported{};
            return CellValue::of_text(std::move(out));
        }
        if (sign[0] == '=' || sign[0] == '<' || sign[0] == '>') {
            const auto right = one(other);
            const bool ordered = sign != "=" && sign != "<>";
            const int order = compare(left, right, ordered);
            const bool out = sign == "=" ? order == 0 : sign == "<>" ? order != 0 : sign == "<" ? order < 0 : sign == "<=" ? order <= 0 : sign == ">" ? order > 0 : order >= 0;
            return CellValue::of_bool(out);
        }
        const double a = as_number(left);
        const double b = number(other);
        double out = 0;
        switch (sign[0]) {
        case '+': out = a + b; break;
        case '-': out = a - b; break;
        case '*': out = a * b; break;
        case '/':
            if (b == 0) throw ExcelError{"#DIV/0!"};
            out = a / b;
            break;
        case '^': out = power(a, b); break;
        default: throw Unsupported{};
        }
        out = checked(out);
        return CellValue::of_number(outermost && (sign[0] == '+' || sign[0] == '-') ? settled(a, b, out) : out);
    }

    // ---- 函数 ----

    using Function = Operand (Evaluator::*)(const Args&);

    Operand function(const FormulaNode& node) {
        static const std::map<std::string_view, Function> kFunctions{
            {"SUM", &Evaluator::sum}, {"AVERAGE", &Evaluator::average}, {"COUNT", &Evaluator::count}, {"COUNTA", &Evaluator::count_filled},
            {"MIN", &Evaluator::smallest}, {"MAX", &Evaluator::largest}, {"IF", &Evaluator::choose}, {"IFERROR", &Evaluator::without_error},
            {"AND", &Evaluator::all_true}, {"OR", &Evaluator::any_true}, {"NOT", &Evaluator::opposite}, {"ROUND", &Evaluator::round_nearest},
            {"ROUNDUP", &Evaluator::round_up}, {"ROUNDDOWN", &Evaluator::round_down}, {"ABS", &Evaluator::absolute}, {"INT", &Evaluator::integer},
            {"MOD", &Evaluator::remainder}, {"SUMIF", &Evaluator::sum_if}, {"SUMIFS", &Evaluator::sum_ifs}, {"COUNTIF", &Evaluator::count_ifs},
            {"COUNTIFS", &Evaluator::count_ifs}, {"AVERAGEIF", &Evaluator::average_if}, {"AVERAGEIFS", &Evaluator::average_ifs},
            {"VLOOKUP", &Evaluator::vertical_lookup}, {"INDEX", &Evaluator::index}, {"MATCH", &Evaluator::match}, {"LEFT", &Evaluator::left},
            {"RIGHT", &Evaluator::right}, {"MID", &Evaluator::middle}, {"LEN", &Evaluator::length}, {"TRIM", &Evaluator::trim},
            {"CONCATENATE", &Evaluator::concatenate}, {"DATE", &Evaluator::date}, {"YEAR", &Evaluator::year}, {"MONTH", &Evaluator::month},
            {"DAY", &Evaluator::day}};
        const auto found = kFunctions.find(node.text);
        if (found == kFunctions.end()) throw Unsupported{};
        return (this->*found->second)(node.children);
    }

    static Operand of(double value) { return {CellValue::of_number(checked(value)), {}}; }
    static Operand of(bool value) { return {CellValue::of_bool(value), {}}; }
    static Operand of(std::string value) { return {CellValue::of_text(std::move(value)), {}}; }

    // 逐个看参数。区域交给 cell,直接写的值交给 direct;省略的参数是空格子。
    // 碰上两种不同的错误时先报哪个说不准。
    template <class Cell, class Direct> void arguments(const Args& args, Cell cell, Direct direct) {
        std::string error;
        const auto failed = [&error](const std::string& code) {
            if (!error.empty() && error != code) throw Unsupported{};
            error = code;
        };
        for (const auto& arg : args) {
            try {
                const auto item = eval(arg);
                if (item.area) {
                    Scan scan(*this, *item.area);
                    while (const auto* value = scan.next()) {
                        if (value->kind == Value::Error) failed(value->text);
                        else cell(*value);
                    }
                } else if (item.value.kind == Value::Blank && arg.kind != Kind::Missing) {
                    throw Unsupported{};
                } else {
                    direct(item.value);
                }
            } catch (const ExcelError& problem) {
                failed(problem.code);
            }
        }
        if (!error.empty()) throw ExcelError{error};
    }

    template <class Visit> void numbers(const Args& args, Visit visit) {
        arguments(args, [&visit](const CellValue& value) { if (value.kind == Value::Number) visit(value.number); }, [&visit](const CellValue& value) { visit(as_number(value)); });
    }

    struct Total {
        double sum = 0;
        double before = 0;   // 加最后一个数之前
        double last = 0;
        long long count = 0;
        void add(double value) {
            before = sum;
            last = value;
            sum += value;
            ++count;
        }
    };
    Total total(const Args& args) {
        Total out;
        numbers(args, [&out](double value) { out.add(value); });
        out.sum = settled(out.before, out.last, checked(out.sum));
        return out;
    }
    Operand sum(const Args& args) { return of(total(args).sum); }
    Operand average(const Args& args) {
        const auto all = total(args);
        return of(mean(all.sum, all.count));
    }
    static double mean(double sum, long long count) {
        if (!count) throw ExcelError{"#DIV/0!"};
        return sum / static_cast<double>(count);
    }

    // 数个数时错误值不影响结果。
    template <class Cell, class Direct> Operand counted(const Args& args, Cell cell, Direct direct) {
        long long out = 0;
        for (const auto& arg : args) {
            try {
                const auto item = eval(arg);
                if (item.area) {
                    Scan scan(*this, *item.area);
                    while (const auto* value = scan.next()) out += cell(*value);
                } else if (item.value.kind == Value::Blank && arg.kind != Kind::Missing) {
                    throw Unsupported{};
                } else {
                    out += direct(item.value);
                }
            } catch (const ExcelError&) {
                out += direct(CellValue::of_error("#VALUE!"));
            }
        }
        return of(static_cast<double>(out));
    }
    Operand count(const Args& args) {
        return counted(args, [](const CellValue& value) { return value.kind == Value::Number; }, [](const CellValue& value) {
            try {
                as_number(value);
                return true;
            } catch (const ExcelError&) {
                return false;
            }
        });
    }
    Operand count_filled(const Args& args) {
        return counted(args, [](const CellValue&) { return true; }, [](const CellValue&) { return true; });
    }

    Operand extreme(const Args& args, bool largest) {
        std::optional<double> out;
        numbers(args, [&out, largest](double value) { if (!out || (largest ? value > *out : value < *out)) out = value; });
        return of(out.value_or(0));
    }
    Operand smallest(const Args& args) { return extreme(args, false); }
    Operand largest(const Args& args) { return extreme(args, true); }

    Operand choose(const Args& args) {
        const std::size_t taken = as_truth(one(args[0])) ? 1 : 2;
        return taken < args.size() ? eval(args[taken]) : of(false);
    }
    Operand without_error(const Args& args) {
        try {
            return {one(args[0]), {}};
        } catch (const ExcelError&) {
            return {one(args[1]), {}};
        }
    }

    Operand logical(const Args& args, bool all) {
        bool any = false;
        bool out = all;
        const auto see = [&any, &out, all](bool value) {
            any = true;
            out = all ? out && value : out || value;
        };
        arguments(args, [&see](const CellValue& value) { if (value.kind != Value::Text) see(value.number != 0); }, [&see](const CellValue& value) {
            if (value.kind == Value::Text) throw Unsupported{};
            see(value.number != 0);
        });
        if (!any) throw ExcelError{"#VALUE!"};
        return of(out);
    }
    Operand all_true(const Args& args) { return logical(args, true); }
    Operand any_true(const Args& args) { return logical(args, false); }
    Operand opposite(const Args& args) { return of(!as_truth(one(args[0]))); }

    Operand rounded(const Args& args, Rounding rounding) {
        const double value = number(args[0]);
        return of(round_decimal(value, number(args[1]), rounding));
    }
    Operand round_nearest(const Args& args) { return rounded(args, Rounding::Nearest); }
    Operand round_up(const Args& args) { return rounded(args, Rounding::Up); }
    Operand round_down(const Args& args) { return rounded(args, Rounding::Down); }
    Operand absolute(const Args& args) { return of(std::fabs(number(args[0]))); }
    Operand integer(const Args& args) { return of(whole_part(number(args[0]))); }
    Operand remainder(const Args& args) {
        const double value = number(args[0]);
        const double divisor = number(args[1]);
        if (divisor == 0) throw ExcelError{"#DIV/0!"};
        if (std::fabs(value / divisor) > 1e12) throw Unsupported{}; // Excel 的上限在这附近
        const double out = std::fmod(value, divisor);
        return of(out != 0 && (out < 0) != (divisor < 0) ? out + divisor : out);
    }

    // ---- 按条件统计 ----

    struct Condition {
        SheetRange area;
        Criterion criterion;
    };
    Condition condition(const FormulaNode& where, const FormulaNode& wanted) {
        const auto place = area(where);
        try {
            const auto value = one(wanted);
            if (value.kind == Value::Text && value.text.size() > kMaxLookupText) throw Unsupported{};
            return {place, Criterion(value)};
        } catch (const ExcelError&) {
            throw Unsupported{};
        }
    }
    std::vector<Condition> conditions(const Args& args, std::size_t from) {
        if ((args.size() - from) % 2) throw Unsupported{};
        std::vector<Condition> out;
        for (; from < args.size(); from += 2) {
            out.push_back(condition(args[from], args[from + 1]));
            if (!same_shape(out.back().area, out.front().area)) throw ExcelError{"#VALUE!"};
        }
        return out;
    }
    static bool same_shape(const SheetRange& a, const SheetRange& b) {
        return row_count(a.range) == row_count(b.range) && column_count(a.range) == column_count(b.range);
    }
    bool meets(const Condition& item, int row, int column) {
        const auto value = value_at(item.area.sheet, {item.area.range.first.row + row, item.area.range.first.column + column});
        spend(2);
        return item.criterion.matches(value);
    }

    bool meets_all(const std::vector<Condition>& all, int row, int column) {
        for (const auto& item : all) if (!meets(item, row, column)) return false;
        return true;
    }

    Total matching(const SheetRange& values, const std::vector<Condition>& all) {
        Total out;
        Scan scan(*this, values);
        while (const auto* value = scan.next()) {
            if (value->kind != Value::Number && value->kind != Value::Error) continue;
            if (!meets_all(all, scan.at().row - values.range.first.row, scan.at().column - values.range.first.column)) continue;
            if (value->kind == Value::Error) throw ExcelError{value->text};
            out.add(value->number);
        }
        return out;
    }
    // 求和区域只看左上角,大小照条件区域。
    Total if_total(const Args& args) {
        const std::vector<Condition> all{condition(args[0], args[1])};
        auto values = args.size() > 2 ? area(args[2]) : all[0].area;
        values.range.last = {values.range.first.row + row_count(all[0].area.range) - 1, values.range.first.column + column_count(all[0].area.range) - 1};
        if (values.range.last.row > kMaxRow || values.range.last.column > kMaxColumn) throw Unsupported{};
        return matching(values, all);
    }
    Total ifs_total(const Args& args) {
        const auto values = area(args[0]);
        const auto all = conditions(args, 1);
        if (all.empty() || !same_shape(values, all[0].area)) throw ExcelError{"#VALUE!"};
        return matching(values, all);
    }
    Operand sum_if(const Args& args) { return of(if_total(args).sum); }
    Operand sum_ifs(const Args& args) { return of(ifs_total(args).sum); }
    Operand average_if(const Args& args) {
        const auto all = if_total(args);
        return of(mean(all.sum, all.count));
    }
    Operand average_ifs(const Args& args) {
        const auto all = ifs_total(args);
        return of(mean(all.sum, all.count));
    }

    Operand count_ifs(const Args& args) {
        const auto all = conditions(args, 0);
        if (all.empty()) throw Unsupported{};
        const auto offset = [](const Condition& item, CellAt at) {
            return CellAt{at.row - item.area.range.first.row, at.column - item.area.range.first.column};
        };
        // 有条件不要空格子时,只看它那一片里有内容的格子就够了。
        const auto narrow = std::find_if(all.begin(), all.end(), [](const Condition& item) { return !item.criterion.matches(CellValue{}); });
        if (narrow != all.end()) {
            long long out = 0;
            Scan scan(*this, narrow->area);
            while (scan.next()) {
                const auto place = offset(*narrow, scan.at());
                out += meets_all(all, place.row, place.column);
            }
            return of(static_cast<double>(out));
        }
        // 都要空格子:总数减去有内容又不符合的。
        std::vector<CellAt> failed;
        for (const auto& item : all) {
            Scan scan(*this, item.area);
            while (const auto* value = scan.next()) if (!item.criterion.matches(*value)) failed.push_back(offset(item, scan.at()));
        }
        std::sort(failed.begin(), failed.end());
        failed.erase(std::unique(failed.begin(), failed.end()), failed.end());
        return of(static_cast<double>(all[0].area.range.size() - static_cast<long long>(failed.size())));
    }

    // ---- 查找 ----

    // 在一行或一列里找,返回第几个(从 1 数)。order:0 完全一样,1 升序里不超过它的最后一个,-1 降序里不小于它的最后一个。
    std::optional<int> position(const CellValue& given, const SheetRange& line, int order) {
        const auto wanted = given.kind == Value::Blank ? CellValue::of_number(0) : given;
        const auto place = [&line](CellAt at) { return (at.row - line.range.first.row) + (at.column - line.range.first.column) + 1; };
        Scan scan(*this, line);
        if (!order) {
            if (wanted.kind == Value::Text && wanted.text.size() > kMaxLookupText) throw Unsupported{};
            const TextPattern pattern(wanted.kind == Value::Text ? wanted.text : std::string{});
            while (const auto* value = scan.next()) {
                if (value->kind != wanted.kind) continue;
                if (wanted.kind == Value::Text) spend(2);
                if (wanted.kind == Value::Text ? pattern.matches(value->text) : value->number == wanted.number) return place(scan.at());
            }
            return std::nullopt;
        }
        // 不是从头排好的一串数字时,结果取决于 Excel 从哪里开始找。
        if (wanted.kind != Value::Number) throw Unsupported{};
        std::optional<int> out;
        int expected = 1;
        double before = 0;
        while (const auto* value = scan.next()) {
            const int here = place(scan.at());
            if (value->kind != Value::Number || here != expected++) throw Unsupported{};
            const double step = (value->number - before) * order;
            if (here > 1 && (step < 0 || (step == 0 && order < 0))) throw Unsupported{};
            before = value->number;
            if (value->number != wanted.number && fifteen_digits(value->number) == fifteen_digits(wanted.number)) throw Unsupported{};
            if ((wanted.number - value->number) * order >= 0) out = here;
        }
        return out;
    }

    Operand vertical_lookup(const Args& args) {
        const auto wanted = one(args[0]);
        const auto place = area(args[1]);
        const double column = std::trunc(number(args[2]));
        const bool sorted = args.size() < 4 || as_truth(one(args[3]));
        const SheetRange keys{place.sheet, {place.range.first, {place.range.last.row, place.range.first.column}}};
        const auto row = position(wanted, keys, sorted ? 1 : 0);
        if (!row) throw ExcelError{"#N/A"};
        if (column < 1) throw ExcelError{"#VALUE!"};
        if (column > column_count(place.range)) throw ExcelError{"#REF!"};
        const auto out = value_at(place.sheet, {place.range.first.row + *row - 1, place.range.first.column + static_cast<int>(column) - 1});
        if (out.kind == Value::Error) throw ExcelError{out.text};
        return {out, {}};
    }

    Operand match(const Args& args) {
        const auto wanted = one(args[0]);
        const auto line = area(args[1]);
        const double order = number(args, 2, 1);
        if (order != std::trunc(order)) throw Unsupported{};
        if (row_count(line.range) != 1 && column_count(line.range) != 1) throw ExcelError{"#N/A"};
        const auto found = position(wanted, line, order > 0 ? 1 : order < 0 ? -1 : 0);
        if (!found) throw ExcelError{"#N/A"};
        return of(static_cast<double>(*found));
    }

    Operand index(const Args& args) {
        if (args.size() > 3) throw Unsupported{};
        auto out = area(args[0]);
        const int rows = row_count(out.range);
        const int columns = column_count(out.range);
        double row = std::trunc(number(args[1]));
        double column = std::trunc(number(args, 2, 0));
        if (args.size() == 2) {
            if (rows == 1 && columns > 1) std::swap(row, column);
            else if (columns > 1 && row != 0) throw ExcelError{"#REF!"};
        }
        if (row < 0 || column < 0) throw ExcelError{"#VALUE!"};
        if (row > rows || column > columns) throw ExcelError{"#REF!"};
        if (row > 0) out.range.first.row = out.range.last.row = out.range.first.row + static_cast<int>(row) - 1;
        if (column > 0) out.range.first.column = out.range.last.column = out.range.first.column + static_cast<int>(column) - 1;
        return {{}, out};
    }

    // ---- 文字 ----

    // 按字切开。一个字占两个位置的(表情等)不同版本的 Excel 数法不同。
    static std::vector<std::string> letters(const std::string& text) {
        std::vector<std::string> out;
        for (const char c : text) {
            const auto byte = static_cast<unsigned char>(c);
            if (byte >= 0xF0) throw Unsupported{};
            if ((byte & 0xC0) != 0x80) out.emplace_back();
            if (out.empty()) throw Unsupported{};
            out.back() += c;
        }
        return out;
    }
    static std::string joined(const std::vector<std::string>& all, double from, double count) {
        std::string out;
        for (auto i = static_cast<std::size_t>(from); i < all.size() && static_cast<double>(i) < from + count; ++i) out += all[i];
        return out;
    }
    Operand end_of(const Args& args, bool from_left) {
        const auto all = letters(text(args[0]));
        const double count = std::trunc(number(args, 1, 1));
        if (count < 0) throw ExcelError{"#VALUE!"};
        const auto size = static_cast<double>(all.size());
        return of(joined(all, from_left || count >= size ? 0 : size - count, count));
    }
    Operand left(const Args& args) { return end_of(args, true); }
    Operand right(const Args& args) { return end_of(args, false); }
    Operand middle(const Args& args) {
        const auto all = letters(text(args[0]));
        const double start = std::trunc(number(args[1]));
        const double count = std::trunc(number(args[2]));
        if (start < 1 || count < 0) throw ExcelError{"#VALUE!"};
        return of(start > static_cast<double>(all.size()) ? std::string{} : joined(all, start - 1, count));
    }
    Operand length(const Args& args) { return of(static_cast<double>(letters(text(args[0])).size())); }
    Operand trim(const Args& args) {
        const auto source = text(args[0]);
        if (source.find("\xE3\x80\x80") != std::string::npos) throw Unsupported{}; // 全角空格,随语言版本变
        std::string out;
        for (const char c : source) if (c != ' ' || (!out.empty() && out.back() != ' ')) out += c;
        if (!out.empty() && out.back() == ' ') out.pop_back();
        return of(std::move(out));
    }
    Operand concatenate(const Args& args) {
        std::string out;
        for (const auto& arg : args) {
            out += text(arg);
            if (out.size() > kMaxText) throw Unsupported{};
        }
        return of(std::move(out));
    }

    // ---- 日期 ----

    Operand date(const Args& args) {
        const double year = number(args[0]);
        const double month = number(args[1]);
        return of(date_number(year, month, number(args[2])));
    }
    Operand year(const Args& args) { return of(static_cast<double>(date_parts(number(args[0])).year)); }
    Operand month(const Args& args) { return of(static_cast<double>(date_parts(number(args[0])).month)); }
    Operand day(const Args& args) { return of(static_cast<double>(date_parts(number(args[0])).day)); }

    const Workbook& workbook_;
    CalcCells& cells_;
    long long& steps_;
    SheetCellAt at_;
    int rows_;
    int columns_;
};

} // namespace

// 一格公式先算它用到的,再算它自己。链条可以有几万格长,所以自己记着走到哪里,不递归。
class FormulaCalculator::Engine {
public:
    Engine(const Workbook& workbook, const std::map<int, CellChanges>& changes, const std::vector<SheetCellAt>& stale)
        : workbook_(workbook), cells_(workbook, changes, stale), usual_(!workbook.date1904() && !workbook.uses_shown_precision()) {}

    std::optional<CellValue> result(const SheetCellAt& at) {
        if (!usual_) return std::nullopt;
        const auto* cell = cells_.column(at.sheet, at.at.column).find(at.at.row);
        if (!cell || cell->pending < 0) return std::nullopt;
        const int id = cell->pending;
        finish(id);
        const auto& formula = cells_.pending(id);
        return formula.state == PendingFormula::State::Done ? std::optional<CellValue>(formula.result) : std::nullopt;
    }

private:
    using State = PendingFormula::State;
    struct Frame {
        int id = 0;
        std::vector<int> needs;
        std::size_t next = 0;
    };

    void finish(int wanted) {
        std::vector<Frame> path;
        open(wanted, path);
        while (!path.empty()) {
            auto& frame = path.back();
            if (frame.next < frame.needs.size()) {
                const int id = frame.needs[frame.next++];
                const auto state = cells_.pending(id).state;
                if (state == State::New) open(id, path);
                else if (state == State::Open) mark_circle(id, path);
                continue;
            }
            evaluate(frame.id);
            path.pop_back();
        }
    }

    void open(int id, std::vector<Frame>& path) {
        if (cells_.pending(id).state != State::New) return;
        cells_.pending(id).state = State::Open;
        path.push_back({id, needs_of(id), 0});
    }

    // 从 id 绕一圈又回到 id,圈里的都算不了。
    void mark_circle(int id, const std::vector<Frame>& path) {
        for (auto frame = path.rbegin(); frame != path.rend(); ++frame) {
            cells_.pending(frame->id).circular = true;
            if (frame->id == id) return;
        }
    }

    std::vector<int> needs_of(int id) {
        auto& formula = cells_.pending(id);
        std::vector<int> out;
        if (!formula.formula || steps_ > kMaxSteps) return out;
        const auto inputs = formula_inputs(workbook_, *formula.formula, formula.at, formula.rows, formula.columns);
        if (inputs.anywhere) {
            formula.formula = nullptr;
            return out;
        }
        for (const auto& area : inputs.ranges) {
            const int last = std::min(area.range.last.column, cells_.last_column(area.sheet));
            for (int c = area.range.first.column; c <= last; ++c) {
                const auto& column = cells_.column(area.sheet, c);
                if (!column.has_pending) continue;
                auto cell = std::lower_bound(column.cells.begin(), column.cells.end(), area.range.first.row, [](const CalcCell& item, int row) { return item.row < row; });
                for (; cell != column.cells.end() && cell->row <= area.range.last.row; ++cell) {
                    ++steps_;
                    if (cell->pending < 0) continue;
                    const auto state = cells_.pending(cell->pending).state;
                    if (state != State::New && state != State::Open) continue;
                    steps_ += 4;
                    out.push_back(cell->pending);
                }
            }
        }
        return out;
    }

    void evaluate(int id) {
        auto& formula = cells_.pending(id);
        formula.state = State::Failed;
        if (formula.formula && !formula.circular && steps_ <= kMaxSteps) {
            try {
                formula.result = Evaluator(workbook_, cells_, steps_, formula).run(formula.formula->root);
                formula.state = State::Done;
            } catch (const calc::ExcelError& error) {
                formula.result = CellValue::of_error(error.code);
                formula.state = State::Done;
            } catch (const calc::Unsupported&) {
            }
        }
    }

    const Workbook& workbook_;
    calc::CalcCells cells_;
    bool usual_;           // 1904 日期和「以显示的精度计算」都按别的规则算
    long long steps_ = 0;
};

FormulaCalculator::FormulaCalculator(const Workbook& workbook, const std::map<int, CellChanges>& changes, const std::vector<SheetCellAt>& stale)
    : engine_(std::make_unique<Engine>(workbook, changes, stale)) {}
FormulaCalculator::~FormulaCalculator() = default;

std::optional<CellValue> FormulaCalculator::result(const SheetCellAt& at) { return engine_->result(at); }

} // namespace acecode::documents
