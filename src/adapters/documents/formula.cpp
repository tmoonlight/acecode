#include "formula.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <map>
#include <set>

namespace acecode::documents {
namespace {

constexpr int kMaxDepth = 128;

struct SyntaxError {
    std::string message;
};

bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_name_char(char c) {
    return is_letter(c) || is_digit(c) || c == '_' || c == '.' || c == '\\' || c == '?' || static_cast<unsigned char>(c) >= 0x80;
}

std::string upper(std::string text) {
    for (auto& c : text) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return text;
}

// 去掉文件里给新函数加的前缀。
std::string plain_function(std::string name) {
    for (const std::string_view prefix : {"_XLFN.", "_XLWS.", "_XLUDF."}) {
        if (name.rfind(prefix, 0) == 0) name.erase(0, prefix.size());
    }
    return name;
}

class Parser {
public:
    explicit Parser(const std::string& text) : text_(text) {}

    Formula parse() {
        out_.root = comparison(0);
        skip();
        if (at_ != text_.size()) fail("unexpected \"" + text_.substr(at_, 12) + "\"");
        return std::move(out_);
    }

private:
    [[noreturn]] static void fail(std::string message) { throw SyntaxError{std::move(message)}; }

    char peek(std::size_t ahead = 0) const { return at_ + ahead < text_.size() ? text_[at_ + ahead] : '\0'; }
    void skip() { while (at_ < text_.size() && (text_[at_] == ' ' || text_[at_] == '\n' || text_[at_] == '\r' || text_[at_] == '\t')) ++at_; }
    bool take(char c) {
        skip();
        if (peek() != c) return false;
        ++at_;
        return true;
    }

    static FormulaNode binary(std::string op, FormulaNode left, FormulaNode right) {
        FormulaNode node;
        node.kind = FormulaNode::Kind::Binary;
        node.text = std::move(op);
        node.children.push_back(std::move(left));
        node.children.push_back(std::move(right));
        return node;
    }

    // 优先级从低到高:比较 < 连接 < 加减 < 乘除 < 乘方 < 百分号 < 负号 < 引用运算。
    FormulaNode comparison(int depth) {
        if (depth > kMaxDepth) fail("too many nested parentheses");
        auto left = concatenation(depth);
        while (true) {
            skip();
            std::string op;
            if (peek() == '<' && (peek(1) == '=' || peek(1) == '>')) op = text_.substr(at_, 2);
            else if (peek() == '>' && peek(1) == '=') op = ">=";
            else if (peek() == '<' || peek() == '>' || peek() == '=') op = std::string(1, peek());
            else return left;
            at_ += op.size();
            left = binary(op, std::move(left), concatenation(depth));
        }
    }
    FormulaNode concatenation(int depth) {
        auto left = sum(depth);
        while (take('&')) left = binary("&", std::move(left), sum(depth));
        return left;
    }
    FormulaNode sum(int depth) {
        auto left = product(depth);
        while (true) {
            skip();
            const char c = peek();
            if (c != '+' && c != '-') return left;
            ++at_;
            left = binary(std::string(1, c), std::move(left), product(depth));
        }
    }
    FormulaNode product(int depth) {
        auto left = power(depth);
        while (true) {
            skip();
            const char c = peek();
            if (c != '*' && c != '/') return left;
            ++at_;
            left = binary(std::string(1, c), std::move(left), power(depth));
        }
    }
    FormulaNode power(int depth) {
        auto left = percent(depth);
        while (take('^')) left = binary("^", std::move(left), percent(depth));
        return left;
    }
    FormulaNode percent(int depth) {
        auto inner = prefix(depth);
        while (take('%')) {
            FormulaNode node;
            node.kind = FormulaNode::Kind::Percent;
            node.children.push_back(std::move(inner));
            inner = std::move(node);
        }
        return inner;
    }
    FormulaNode prefix(int depth) {
        if (depth > kMaxDepth) fail("too many signs in a row");
        skip();
        const char c = peek();
        if (c != '-' && c != '+' && c != '@') return intersection(depth);
        ++at_;
        FormulaNode node;
        node.kind = FormulaNode::Kind::Prefix;
        node.text = std::string(1, c);
        node.children.push_back(prefix(depth + 1));
        return node;
    }

    static bool is_reference(const FormulaNode& node) {
        using Kind = FormulaNode::Kind;
        if (node.kind == Kind::Binary) return node.text == ":" || node.text == " " || node.text == ",";
        return node.kind == Kind::Reference || node.kind == Kind::Name || node.kind == Kind::Table || node.kind == Kind::Function ||
               node.kind == Kind::Spill || node.kind == Kind::Error;
    }

    // 两个引用之间只有空格表示取交集。
    FormulaNode intersection(int depth) {
        auto left = range(depth);
        while (is_reference(left)) {
            const auto before = at_;
            skip();
            const char c = peek();
            if (at_ == before || !(is_letter(c) || c == '$' || c == '\'' || c == '_' || c == '(' || static_cast<unsigned char>(c) >= 0x80)) return left;
            left = binary(" ", std::move(left), range(depth));
        }
        return left;
    }
    FormulaNode range(int depth) {
        auto left = primary(depth);
        while (true) {
            // LAMBDA(x,x+1)(2):算出来的是函数,接着给参数
            if (peek() == '(' && left.kind == FormulaNode::Kind::Function && (left.text == "LAMBDA" || left.text == "LET")) {
                auto call = function("LAMBDA", depth);
                call.children.insert(call.children.begin(), std::move(left));
                left = std::move(call);
                continue;
            }
            if (peek() == '#' && is_reference(left)) {
                ++at_;
                FormulaNode node;
                node.kind = FormulaNode::Kind::Spill;
                node.children.push_back(std::move(left));
                left = std::move(node);
                continue;
            }
            const auto before = at_;
            skip();
            if (peek() != ':' || !is_reference(left)) {
                at_ = before;
                return left;
            }
            ++at_;
            skip();
            left = binary(":", std::move(left), primary(depth));
        }
    }

    FormulaNode primary(int depth) {
        skip();
        const char c = peek();
        if (c == '\0') fail("the formula ends too early");
        if (c == '(') return parenthesized(depth);
        if (c == '{') return array();
        if (c == '"') return text_literal();
        if (c == '#') return error_literal();
        if (c == '[') return bracketed();
        if (is_digit(c) && !starts_row_range()) return number();
        if (c == '.' && is_digit(peek(1))) return number();
        if (c == '\'') return quoted_sheet();
        if (c == '$' || is_name_char(c)) return word(depth);
        fail("unexpected \"" + std::string(1, c) + "\"");
    }

    FormulaNode parenthesized(int depth) {
        ++at_;
        auto inner = comparison(depth + 1);
        while (take(',')) inner = binary(",", std::move(inner), comparison(depth + 1)); // 引用的并集
        if (!take(')')) fail("a closing parenthesis is missing");
        inner.grouped = true;
        return inner;
    }

    FormulaNode number() {
        char* stop = nullptr;
        // 十六进制之类的写法不会出现:开头一定是数字或小数点,x 会留给后面报错。
        std::size_t end = at_;
        while (is_digit(peek(end - at_))) ++end;
        if (end < text_.size() && text_[end] == '.') ++end;
        while (end < text_.size() && is_digit(text_[end])) ++end;
        if (end < text_.size() && (text_[end] == 'e' || text_[end] == 'E')) {
            auto exponent = end + 1;
            if (exponent < text_.size() && (text_[exponent] == '+' || text_[exponent] == '-')) ++exponent;
            if (exponent < text_.size() && is_digit(text_[exponent])) {
                while (exponent < text_.size() && is_digit(text_[exponent])) ++exponent;
                end = exponent;
            }
        }
        const auto literal = text_.substr(at_, end - at_);
        FormulaNode node;
        node.kind = FormulaNode::Kind::Number;
        node.number = std::strtod(literal.c_str(), &stop);
        at_ = end;
        if (is_name_char(peek()) || peek() == '(') fail("unexpected \"" + text_.substr(at_, 12) + "\" after a number");
        return node;
    }

    std::string quoted(char quote) {
        std::string out;
        ++at_;
        while (true) {
            if (at_ >= text_.size()) fail("a closing quote is missing");
            const char c = text_[at_++];
            if (c != quote) out += c;
            else if (peek() == quote) out += text_[at_++];
            else return out;
        }
    }

    FormulaNode text_literal() {
        FormulaNode node;
        node.kind = FormulaNode::Kind::Text;
        node.text = quoted('"');
        return node;
    }

    FormulaNode error_literal() {
        for (const std::string_view name : {"#NULL!", "#DIV/0!", "#VALUE!", "#REF!", "#NAME?", "#NUM!", "#N/A", "#GETTING_DATA", "#SPILL!", "#CALC!"}) {
            if (text_.compare(at_, name.size(), name) != 0) continue;
            at_ += name.size();
            FormulaNode node;
            node.kind = FormulaNode::Kind::Error;
            node.text = std::string(name);
            return node;
        }
        fail("unknown error value");
    }

    FormulaNode array() {
        FormulaNode node;
        node.kind = FormulaNode::Kind::Array;
        ++at_;
        std::size_t columns = 0;
        std::size_t in_row = 0;
        while (true) {
            skip();
            const char c = peek();
            if (c == '"') node.children.push_back(text_literal());
            else if (c == '#') node.children.push_back(error_literal());
            else if (is_letter(c)) {
                const auto start = at_;
                while (is_letter(peek())) ++at_;
                const auto name = upper(text_.substr(start, at_ - start));
                if (name != "TRUE" && name != "FALSE") fail("an array can only hold constants");
                node.children.push_back(boolean(name == "TRUE"));
            } else {
                const bool negative = c == '-';
                if (c == '-' || c == '+') ++at_;
                if (!is_digit(peek()) && peek() != '.') fail("an array can only hold constants");
                node.children.push_back(number());
                if (negative) node.children.back().number = -node.children.back().number;
            }
            ++in_row;
            if (take(',')) continue;
            if (columns && columns != in_row) fail("the rows of an array must have the same length");
            columns = in_row;
            in_row = 0;
            if (take(';')) continue;
            if (!take('}')) fail("a closing brace is missing");
            node.number = static_cast<double>(columns);
            return node;
        }
    }

    static FormulaNode boolean(bool value) {
        FormulaNode node;
        node.kind = FormulaNode::Kind::Bool;
        node.number = value ? 1 : 0;
        return node;
    }

    // [1]Sheet1!A1:外部工作簿。单独的 [列名] 是表格里的本行写法。
    FormulaNode bracketed() {
        const auto start = at_;
        const auto close = text_.find(']', at_);
        if (close == std::string::npos) fail("a closing bracket is missing");
        const auto workbook = text_.substr(at_ + 1, close - at_ - 1);
        at_ = close + 1;
        std::string sheet;
        if (peek() == '\'') fail("unexpected quote after a workbook name");
        while (is_name_char(peek()) || peek() == ' ') sheet += text_[at_++];
        if (peek() == '!') {
            ++at_;
            return after_sheet(workbook, sheet, {});
        }
        at_ = start;
        return table({});
    }

    FormulaNode quoted_sheet() {
        auto name = quoted('\'');
        if (peek() != '!') fail("a sheet name must be followed by \"!\"");
        ++at_;
        std::string workbook;
        const auto open = name.rfind('[');
        const auto close = name.rfind(']');
        if (open != std::string::npos && close != std::string::npos && close > open) {
            workbook = name.substr(0, open) + name.substr(open + 1, close - open - 1);
            name = name.substr(close + 1);
        }
        std::string last;
        if (const auto colon = name.find(':'); colon != std::string::npos) {
            last = name.substr(colon + 1);
            name = name.substr(0, colon);
        }
        return after_sheet(workbook, name, last);
    }

    FormulaNode after_sheet(const std::string& workbook, const std::string& sheet, const std::string& last) {
        if (peek() == '#') return error_literal();
        if (auto found = address()) {
            found->ref.workbook = workbook;
            found->ref.sheet = sheet;
            found->ref.last_sheet = last;
            out_.refs.push_back(found->ref);
            return std::move(*found);
        }
        const auto start = at_;
        while (is_name_char(peek())) ++at_;
        if (at_ == start) fail("a cell address is expected after the sheet name");
        FormulaNode node;
        node.kind = FormulaNode::Kind::Name;
        node.text = text_.substr(start, at_ - start);
        node.sheet = workbook.empty() ? sheet : "[" + workbook + "]" + sheet;
        return node;
    }

    bool starts_row_range() const {
        std::size_t i = 0;
        while (is_digit(peek(i))) ++i;
        if (peek(i) != ':') return false;
        ++i;
        if (peek(i) == '$') ++i;
        return is_digit(peek(i));
    }

    // 从当前位置读一个地址;读不出来位置不动。
    std::optional<FormulaNode> address() {
        const auto start = at_;
        const auto piece = [this](std::size_t from) {
            auto end = from;
            while (end < text_.size() && (is_letter(text_[end]) || is_digit(text_[end]) || text_[end] == '$')) ++end;
            return end;
        };
        const auto first_end = piece(start);
        if (first_end == start) return std::nullopt;
        const auto ends_here = [this](std::size_t at) {
            return at >= text_.size() || !(is_name_char(text_[at]) || text_[at] == '(' || text_[at] == '!' || text_[at] == '[');
        };
        const auto left = text_.substr(start, first_end - start);
        FormulaNode node;
        node.kind = FormulaNode::Kind::Reference;
        auto& ref = node.ref;
        ref.begin = start;
        const auto flags = [&ref](const std::string& part, int corner) {
            ref.fixed_column[corner] = !part.empty() && part[0] == '$';
            ref.fixed_row[corner] = part.find('$', 1) != std::string::npos;
        };
        if (first_end < text_.size() && text_[first_end] == ':') {
            const auto second_end = piece(first_end + 1);
            const auto right = text_.substr(first_end + 1, second_end - first_end - 1);
            const auto whole = parse_range(left + ":" + right);
            if (whole && ends_here(second_end)) {
                ref.whole_columns = !parse_cell(left) && !is_digit(left.back());
                ref.whole_rows = !parse_cell(left) && !ref.whole_columns;
                // 两角写反时(B2:A1)按摆正后的范围算,绝对标记不再可靠,一律当成原样。
                ref.range = *whole;
                flags(left, 0);
                flags(right, 1);
                if (ref.whole_rows) {
                    ref.fixed_row[0] = left[0] == '$';
                    ref.fixed_row[1] = right[0] == '$';
                }
                ref.single = false;
                ref.end = second_end;
                at_ = second_end;
                return node;
            }
        }
        const auto cell = parse_cell(left);
        if (!cell || !ends_here(first_end)) return std::nullopt;
        ref.range = {*cell, *cell};
        flags(left, 0);
        flags(left, 1);
        ref.end = first_end;
        at_ = first_end;
        return node;
    }

    FormulaNode word(int depth) {
        if (auto found = address()) {
            out_.refs.push_back(found->ref);
            return std::move(*found);
        }
        const auto start = at_;
        while (is_name_char(peek()) || (peek() == '$' && at_ == start)) ++at_;
        auto name = text_.substr(start, at_ - start);
        if (name.empty() || name == "$") fail("unexpected \"" + text_.substr(start, 12) + "\"");
        if (peek() == '!') {
            ++at_;
            return after_sheet({}, name, {});
        }
        if (peek() == ':') {
            // 一月:三月!A1
            auto end = at_ + 1;
            while (end < text_.size() && is_name_char(text_[end])) ++end;
            if (end > at_ + 1 && end < text_.size() && text_[end] == '!') {
                const auto last = text_.substr(at_ + 1, end - at_ - 1);
                at_ = end + 1;
                return after_sheet({}, name, last);
            }
        }
        if (peek() == '[') return table(name);
        if (peek() == '(') return function(name, depth);
        const auto constant = upper(name);
        if (constant == "TRUE" || constant == "FALSE") return boolean(constant == "TRUE");
        if (is_digit(name[0]) || name[0] == '.') fail("unexpected \"" + name + "\"");
        FormulaNode node;
        node.kind = FormulaNode::Kind::Name;
        node.text = name;
        return node;
    }

    FormulaNode function(const std::string& name, int depth) {
        FormulaNode node;
        node.kind = FormulaNode::Kind::Function;
        node.text = plain_function(upper(name));
        ++at_;
        if (take(')')) return node;
        while (true) {
            skip();
            if (peek() == ',' || peek() == ')') node.children.emplace_back(); // 省略的参数
            else node.children.push_back(comparison(depth + 1));
            if (take(',')) continue;
            if (!take(')')) fail("a closing parenthesis is missing after " + node.text);
            return node;
        }
    }

    // 表1[金额]、表1[[#Totals],[金额]]、[@金额]。方括号里用 ' 转义。
    FormulaNode table(const std::string& name) {
        FormulaNode node;
        node.kind = FormulaNode::Kind::Table;
        node.text = name;
        node.begin = at_ - name.size();
        int depth = 0;
        std::string item;
        do {
            if (at_ >= text_.size()) fail("a closing bracket is missing");
            const char c = text_[at_++];
            if (c == '\'' && at_ < text_.size()) {
                item += text_[at_++];
            } else if (c == '[') {
                ++depth;
                if (depth > 2) fail("too many brackets");
                item.clear();
            } else if (c == ']') {
                --depth;
                if (!item.empty()) node.columns.push_back(item);
                item.clear();
            } else if (depth == 1 && (c == ',' || c == ':' || c == ' ' || c == '@') && (item.empty() || item == "@")) {
                if (c == '@') node.columns.push_back("#This Row");
                if (c == ':') node.columns.push_back(":");
            } else {
                item += c;
            }
        } while (depth > 0);
        node.end = at_;
        return node;
    }

    const std::string& text_;
    std::size_t at_ = 0;
    Formula out_;
};

// 2010 年以后加的函数,文件里要带前缀,否则 Excel 显示 #NAME?。
const std::set<std::string>& prefixed_functions() {
    static const std::set<std::string> names{
        "XLOOKUP", "XMATCH", "FILTER", "UNIQUE", "SORT", "SORTBY", "SEQUENCE", "RANDARRAY", "LET", "LAMBDA", "IFS", "SWITCH",
        "MAXIFS", "MINIFS", "CONCAT", "TEXTJOIN", "TEXTSPLIT", "TEXTBEFORE", "TEXTAFTER", "VSTACK", "HSTACK", "TOCOL", "TOROW",
        "WRAPROWS", "WRAPCOLS", "TAKE", "DROP", "CHOOSEROWS", "CHOOSECOLS", "EXPAND", "MAP", "REDUCE", "SCAN", "BYROW", "BYCOL",
        "MAKEARRAY", "ISOMITTED", "VALUETOTEXT", "ARRAYTOTEXT", "IFNA", "XOR", "DAYS", "ISOWEEKNUM", "NUMBERVALUE", "UNICHAR",
        "UNICODE", "SHEET", "SHEETS", "FORMULATEXT", "ISFORMULA", "BASE", "DECIMAL", "ARABIC", "PDURATION", "RRI", "FORECAST.LINEAR",
        "FORECAST.ETS", "STDEV.S", "STDEV.P", "VAR.S", "VAR.P", "RANK.EQ", "RANK.AVG", "PERCENTILE.INC", "PERCENTILE.EXC",
        "QUARTILE.INC", "QUARTILE.EXC", "MODE.SNGL", "MODE.MULT", "NORM.DIST", "NORM.INV", "NORM.S.DIST", "NORM.S.INV", "T.TEST",
        "T.DIST", "T.INV", "CHISQ.DIST", "CHISQ.INV", "CHISQ.TEST", "F.DIST", "F.INV", "F.TEST", "BINOM.DIST", "BINOM.INV",
        "POISSON.DIST", "EXPON.DIST", "CONFIDENCE.NORM", "CONFIDENCE.T", "COVARIANCE.P", "COVARIANCE.S", "CEILING.MATH", "FLOOR.MATH",
        "SKEW.P", "GAMMA", "GAUSS", "PHI", "ENCODEURL", "WEBSERVICE", "FILTERXML"};
    return names;
}
bool needs_sheet_prefix(const std::string& name) { return name == "FILTER" || name == "SORT"; }

// 逐个找出公式里的函数名(跳过文字和带引号的工作表名),交给 change 改写。
std::string with_function_names(const std::string& text, std::string (*change)(const std::string& name)) {
    std::string out;
    for (std::size_t at = 0; at < text.size();) {
        const char c = text[at];
        if (c == '"' || c == '\'' || c == '[') {
            // 文字、带引号的工作表名、表格的列名都不是函数。
            const auto close = text.find(c == '[' ? ']' : c, at + 1);
            const auto end = close == std::string::npos ? text.size() : close + 1;
            out.append(text, at, end - at);
            at = end;
            continue;
        }
        if (!is_name_char(c)) {
            out += c;
            ++at;
            continue;
        }
        auto end = at;
        while (end < text.size() && is_name_char(text[end])) ++end;
        const auto name = text.substr(at, end - at);
        out += end < text.size() && text[end] == '(' ? change(name) : name;
        at = end;
    }
    return out;
}

void collect_tables(const FormulaNode& node, std::vector<const FormulaNode*>& out) {
    if (node.kind == FormulaNode::Kind::Table) out.push_back(&node);
    for (const auto& child : node.children) collect_tables(child, out);
}

// 列名里的特殊字符要用单引号转义。
std::string table_item(const std::string& name) {
    std::string out = "[";
    for (const char c : name) {
        if (c == '[' || c == ']' || c == '\'' || c == '@' || (c == '#' && name.front() != '#')) out += '\'';
        out += c;
    }
    return out + "]";
}

std::string stored_table(const FormulaNode& node, const std::string& table) {
    std::string out = table + "[";
    if (node.columns.size() == 1) return table + table_item(node.columns.front());
    for (std::size_t i = 0; i < node.columns.size(); ++i) {
        if (node.columns[i] == ":") {
            out += ":";
            continue;
        }
        if (i > 0 && node.columns[i - 1] != ":") out += ",";
        out += table_item(node.columns[i]);
    }
    return out + "]";
}

} // namespace

std::optional<Formula> parse_formula(const std::string& text, std::string* error) {
    try {
        return Parser(text).parse();
    } catch (const SyntaxError& problem) {
        if (error) *error = problem.message;
        return std::nullopt;
    }
}

std::optional<CellRange> moved_range(const FormulaRef& ref, int rows, int columns) {
    auto range = ref.range;
    bool lost = false;
    const auto shift = [&lost](int& value, bool fixed, int by, int limit) {
        if (!fixed) value += by;
        if (value < 1 || value > limit) lost = true;
    };
    if (!ref.whole_columns) {
        shift(range.first.row, ref.fixed_row[0], rows, kMaxRow);
        shift(range.last.row, ref.fixed_row[1], rows, kMaxRow);
    }
    if (!ref.whole_rows) {
        shift(range.first.column, ref.fixed_column[0], columns, kMaxColumn);
        shift(range.last.column, ref.fixed_column[1], columns, kMaxColumn);
    }
    if (lost) return std::nullopt;
    // 一头固定一头移动时两角可能换了先后。
    if (range.first.row > range.last.row) std::swap(range.first.row, range.last.row);
    if (range.first.column > range.last.column) std::swap(range.first.column, range.last.column);
    return range;
}

std::optional<std::string> moved_formula(const std::string& text, int rows, int columns) {
    const auto formula = parse_formula(text);
    if (!formula) return std::nullopt;
    if (!rows && !columns) return text;
    std::string out;
    std::size_t at = 0;
    for (const auto& ref : formula->refs) {
        out.append(text, at, ref.begin - at);
        at = ref.end;
        if (!moved_range(ref, rows, columns)) {
            out += "#REF!";
            continue;
        }
        const auto corner = [&ref, rows, columns](CellAt cell, int index) {
            std::string part;
            if (!ref.whole_rows) part += ref.fixed_column[index] ? "$" + column_name(cell.column) : column_name(cell.column + columns);
            if (!ref.whole_columns) part += ref.fixed_row[index] ? "$" + std::to_string(cell.row) : std::to_string(cell.row + rows);
            return part;
        };
        out += corner(ref.range.first, 0);
        if (!ref.single) out += ":" + corner(ref.range.last, 1);
    }
    out.append(text, at, text.size() - at);
    return out;
}

std::string stored_formula(const std::string& text, const std::string& table) {
    const auto formula = parse_formula(text);
    if (!formula) return text;
    std::vector<const FormulaNode*> tables;
    collect_tables(formula->root, tables);
    std::string out;
    std::size_t at = 0;
    for (const auto* node : tables) {
        out.append(text, at, node->begin - at);
        const auto source = text.substr(node->begin, node->end - node->begin);
        const bool this_row = !node->columns.empty() && node->columns.front() == "#This Row" && source.find("#This Row") == std::string::npos;
        out += node->text.empty() || this_row ? stored_table(*node, node->text.empty() ? table : node->text) : source;
        at = node->end;
    }
    out.append(text, at, text.size() - at);
    return with_function_names(out, [](const std::string& name) {
        const auto plain = plain_function(upper(name));
        if (!prefixed_functions().count(plain)) return name;
        return std::string("_xlfn.") + (needs_sheet_prefix(plain) ? "_xlws." : "") + plain;
    });
}

std::string shown_formula(const std::string& text) {
    if (text.find("_xl") == std::string::npos) return text;
    return with_function_names(text, [](const std::string& name) {
        return name.rfind("_xl", 0) == 0 ? plain_function(upper(name)) : name;
    });
}

std::string argument_problem(const FormulaNode& node) {
    // 参数个数的下限和上限;255 表示不限。
    static const std::map<std::string, std::pair<int, int>> counts{
        {"SUM", {1, 255}}, {"AVERAGE", {1, 255}}, {"COUNT", {1, 255}}, {"COUNTA", {1, 255}}, {"COUNTBLANK", {1, 1}}, {"MIN", {1, 255}},
        {"MAX", {1, 255}}, {"IF", {2, 3}}, {"IFERROR", {2, 2}}, {"IFNA", {2, 2}}, {"AND", {1, 255}}, {"OR", {1, 255}}, {"NOT", {1, 1}},
        {"ROUND", {2, 2}}, {"ROUNDUP", {2, 2}}, {"ROUNDDOWN", {2, 2}}, {"ABS", {1, 1}}, {"INT", {1, 1}}, {"MOD", {2, 2}}, {"SQRT", {1, 1}},
        {"POWER", {2, 2}}, {"PRODUCT", {1, 255}}, {"SUMIF", {2, 3}}, {"SUMIFS", {3, 255}}, {"COUNTIF", {2, 2}}, {"COUNTIFS", {2, 255}},
        {"AVERAGEIF", {2, 3}}, {"AVERAGEIFS", {3, 255}}, {"SUMPRODUCT", {1, 255}}, {"VLOOKUP", {3, 4}}, {"HLOOKUP", {3, 4}},
        {"XLOOKUP", {3, 6}}, {"INDEX", {2, 4}}, {"MATCH", {2, 3}}, {"OFFSET", {3, 5}}, {"INDIRECT", {1, 2}}, {"ROW", {0, 1}},
        {"COLUMN", {0, 1}}, {"ROWS", {1, 1}}, {"COLUMNS", {1, 1}}, {"LEFT", {1, 2}}, {"RIGHT", {1, 2}}, {"MID", {3, 3}}, {"LEN", {1, 1}},
        {"TRIM", {1, 1}}, {"UPPER", {1, 1}}, {"LOWER", {1, 1}}, {"SUBSTITUTE", {3, 4}}, {"REPLACE", {4, 4}}, {"FIND", {2, 3}},
        {"SEARCH", {2, 3}}, {"TEXT", {2, 2}}, {"VALUE", {1, 1}}, {"CONCATENATE", {1, 255}}, {"CONCAT", {1, 255}}, {"TEXTJOIN", {3, 255}},
        {"DATE", {3, 3}}, {"YEAR", {1, 1}}, {"MONTH", {1, 1}}, {"DAY", {1, 1}}, {"HOUR", {1, 1}}, {"MINUTE", {1, 1}}, {"SECOND", {1, 1}},
        {"TODAY", {0, 0}}, {"NOW", {0, 0}}, {"RAND", {0, 0}}, {"PI", {0, 0}}, {"RANDBETWEEN", {2, 2}}, {"WEEKDAY", {1, 2}},
        {"EOMONTH", {2, 2}}, {"EDATE", {2, 2}}, {"DATEDIF", {3, 3}}, {"NETWORKDAYS", {2, 3}}, {"WORKDAY", {2, 3}}, {"ISBLANK", {1, 1}},
        {"ISNUMBER", {1, 1}}, {"ISTEXT", {1, 1}}, {"ISERROR", {1, 1}}, {"ISNA", {1, 1}}, {"NA", {0, 0}}, {"TRUE", {0, 0}}, {"FALSE", {0, 0}},
        {"RANK", {2, 3}}, {"LARGE", {2, 2}}, {"SMALL", {2, 2}}, {"MEDIAN", {1, 255}}, {"STDEV", {1, 255}}, {"SUBTOTAL", {2, 255}},
        {"CHOOSE", {2, 255}}, {"IFS", {2, 255}}, {"PMT", {3, 5}}, {"NPV", {2, 255}}, {"IRR", {1, 2}}, {"TRANSPOSE", {1, 1}}};
    if (node.kind == FormulaNode::Kind::Function) {
        const auto known = counts.find(node.text);
        const auto given = static_cast<int>(node.children.size());
        if (known != counts.end() && (given < known->second.first || given > known->second.second)) {
            return node.text + " does not take " + std::to_string(given) + (given == 1 ? " argument" : " arguments");
        }
    }
    for (const auto& child : node.children) if (auto problem = argument_problem(child); !problem.empty()) return problem;
    return {};
}

} // namespace acecode::documents
