#include "formula_rules.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <nlohmann/json.hpp>
#include <string_view>

namespace acecode::documents::calc {
namespace {

using Kind = CellValue::Kind;

constexpr std::size_t kMaxTextBytes = 32767;   // 超过的可能碰上 Excel 的长度上限
constexpr double kLastDate = 2958465;          // 9999-12-31

[[noreturn]] void value_error() { throw ExcelError{"#VALUE!"}; }

bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

char32_t next_code(std::string_view text, std::size_t& at) {
    const auto lead = static_cast<unsigned char>(text[at++]);
    if (lead < 0x80) return lead;
    const int more = lead < 0xE0 ? 1 : lead < 0xF0 ? 2 : 3;
    char32_t code = lead & (0x3F >> more);
    for (int i = 0; i < more && at < text.size(); ++i) code = (code << 6) | (static_cast<unsigned char>(text[at++]) & 0x3F);
    return code;
}

// 大写换成小写。会不会与别的字相等说不准的(带音标的字母、希腊文……)返回 nullopt。
std::optional<char32_t> folded(char32_t code) {
    if (code < 0x80) return code >= 'A' && code <= 'Z' ? code + 32 : code;
    if (code >= 0xFF21 && code <= 0xFF3A) return code + 32;                 // 全角字母
    if ((code >= 0x3099 && code <= 0x309E) || (code >= 0x30FB && code <= 0x30FE)) return std::nullopt; // 假名的附加符号
    static constexpr std::array<std::pair<char32_t, char32_t>, 14> kPlain{{{0xA7, 0xA7}, {0xB0, 0xB3}, {0xB7, 0xB7}, {0xD7, 0xD7}, {0xF7, 0xF7},
        {0x2010, 0x2027}, {0x2030, 0x203B}, {0x2103, 0x2103}, {0x2190, 0x22FF}, {0x2460, 0x249B}, {0x2500, 0x27BF}, {0x3000, 0x9FFF},
        {0xFF00, 0xFF60}, {0xFFE0, 0xFFE6}}};
    for (const auto& [first, last] : kPlain) if (code >= first && code <= last) return code;
    return std::nullopt;
}

// 带数字的文字里,这些词可能让 Excel 当成日期、时间或金额。
bool date_word(const std::string& word) {
    static constexpr std::array<std::string_view, 19> kNames{"january", "february", "march", "april", "may", "june", "july", "august", "september",
        "october", "november", "december", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday"};
    if (word == "am" || word == "pm" || word == "e") return true;
    return word.size() >= 3 && std::any_of(kNames.begin(), kNames.end(), [&word](std::string_view name) { return name.substr(0, word.size()) == word; });
}

enum class Reading { Number, Text, Unsure };

// 只有数字、正负号、小数点和指数的写法。超过 15 位的会被截断,不在这里算。
bool plain_number(std::string_view text, double& out) {
    std::size_t at = 0;
    int digits = 0;
    if (at < text.size() && (text[at] == '+' || text[at] == '-')) ++at;
    for (; at < text.size() && is_digit(text[at]); ++at) ++digits;
    if (at < text.size() && text[at] == '.') for (++at; at < text.size() && is_digit(text[at]); ++at) ++digits;
    if (!digits || digits > 15) return false;
    if (at < text.size() && (text[at] == 'e' || text[at] == 'E')) {
        const auto start = ++at;
        if (at < text.size() && (text[at] == '+' || text[at] == '-')) ++at;
        const auto first = at;
        while (at < text.size() && is_digit(text[at])) ++at;
        if (at == first || at - start > 3) return false;
    }
    if (at != text.size()) return false;
    out = std::strtod(std::string(text).c_str(), nullptr);
    return std::isfinite(out);
}

// 这段文字用在算式里是不是数字。
Reading read_number(const std::string& text, double& out) {
    const auto begin = text.find_first_not_of(' ');
    if (begin == std::string::npos) return Reading::Text;
    const auto trimmed = text.substr(begin, text.find_last_not_of(' ') - begin + 1);
    if (plain_number(trimmed, out)) return Reading::Number;
    if (const auto date = value_from_json(trimmed, false); date.kind == Kind::Number) { // 2026-12-22
        out = date.number;
        return Reading::Number;
    }
    bool digit = false;
    bool unsure = false;
    bool word = false;     // 有 Excel 不认的字
    bool currency = false;
    for (std::size_t at = 0; at < trimmed.size();) {
        const char c = trimmed[at];
        if (is_letter(c)) {
            std::string letters;
            const bool after_digit = at > 0 && (is_digit(trimmed[at - 1]) || trimmed[at - 1] == ' ');
            while (at < trimmed.size() && is_letter(trimmed[at])) letters += lower(trimmed[at++]);
            if (!date_word(letters) && !(after_digit && (letters == "a" || letters == "p"))) word = true;
            continue;
        }
        const auto code = next_code(trimmed, at);
        digit = digit || (code < 0x80 && is_digit(c)) || (code >= 0xFF10 && code <= 0xFF19);
        currency = currency || c == '$';
        if (code < 0x80) continue;
        static constexpr std::u32string_view kDate = U"年月日时時分秒上下午";
        word = word || (code >= 0x4E00 && code <= 0x9FFF && kDate.find(code) == std::u32string_view::npos);
        unsure = unsure || (code >= 0x0600 && code <= 0x0FFF); // 别的文字的数字
    }
    return (digit || unsure) && (!word || currency) ? Reading::Unsure : Reading::Text; // US$5 是 5,5kg 不是数
}

int exponent_of(double value) { return std::ilogb(value); }

struct Decimal {
    long long digits = 0;    // 15 位有效数字
    int last = 0;            // 最后一位是 10 的几次方
};
Decimal decimal_of(double value) {
    char buffer[40];
    std::snprintf(buffer, sizeof buffer, "%.14e", std::fabs(value));
    Decimal out;
    const char* at = buffer;
    for (; *at && *at != 'e'; ++at) if (is_digit(*at)) out.digits = out.digits * 10 + (*at - '0');
    out.last = std::atoi(at + 1) - 14;
    return out;
}
double number_of(long long digits, int last) {
    char buffer[40];
    std::snprintf(buffer, sizeof buffer, "%llde%d", digits, last);
    return std::strtod(buffer, nullptr);
}

} // namespace

double as_number(const CellValue& value) {
    switch (value.kind) {
    case Kind::Blank: return 0;
    case Kind::Number:
    case Kind::Bool: return value.number;
    case Kind::Error: throw ExcelError{value.text};
    case Kind::Formula: throw Unsupported{};
    case Kind::Text: break;
    }
    double out = 0;
    switch (read_number(value.text, out)) {
    case Reading::Number: return out;
    case Reading::Text: value_error();
    case Reading::Unsure: break;
    }
    throw Unsupported{};
}

bool as_truth(const CellValue& value) {
    if (value.kind != Kind::Text) return as_number(value) != 0;
    std::string word;
    for (const char c : value.text) word += lower(c);
    if (word == "true") return true;
    if (word == "false") return false;
    value_error();
}

std::string as_text(const CellValue& value) {
    switch (value.kind) {
    case Kind::Blank: return {};
    case Kind::Text: return value.text;
    case Kind::Bool: return value.number != 0 ? "TRUE" : "FALSE";
    case Kind::Error: throw ExcelError{value.text};
    case Kind::Formula: throw Unsupported{};
    case Kind::Number: break;
    }
    const auto size = std::fabs(fifteen_digits(value.number));
    // 更大更小的数,Excel 什么时候写成 1E+20 有自己的规则。
    if (size != 0 && (size < 1e-4 || size >= 1e15)) throw Unsupported{};
    return shown_number(value.number);
}

double fifteen_digits(double value) {
    char buffer[40];
    std::snprintf(buffer, sizeof buffer, "%.14e", value);
    return std::strtod(buffer, nullptr);
}

double settled(double a, double b, double total) {
    if (total == 0 || !std::isfinite(total)) return total;
    return exponent_of(total) <= exponent_of(std::max(std::fabs(a), std::fabs(b))) - 50 ? 0 : total;
}

double checked(double value) {
    if (!std::isfinite(value)) throw ExcelError{"#NUM!"};
    return std::fabs(value) < std::numeric_limits<double>::min() ? 0 : value;
}

double round_decimal(double value, double digits, Rounding rounding) {
    if (value == 0) return 0;
    const auto decimal = decimal_of(value);
    const double places = std::trunc(digits);
    // 去掉末尾几位。
    const double drop = -places - decimal.last;
    long long kept = decimal.digits;
    int last = decimal.last;
    if (drop > 0) {
        if (std::fabs(places) > 300) throw Unsupported{};
        last = static_cast<int>(-places);
        long long unit = 1;
        for (int i = 0; i < drop && unit <= decimal.digits * 10; ++i) unit *= 10;
        const auto rest = kept % unit;
        kept /= unit;
        if (rounding == Rounding::Up ? rest > 0 : rounding == Rounding::Nearest && rest >= unit - rest) ++kept;
    }
    return checked(std::copysign(number_of(kept, last), value));
}

double whole_part(double value) {
    if (std::fabs(value) < 1e15) return std::floor(fifteen_digits(value));
    if (value != std::floor(value)) throw Unsupported{};
    return value;
}

bool same_text(const std::string& a, const std::string& b) {
    if (a == b) return true;
    std::size_t x = 0;
    std::size_t y = 0;
    bool same = true;
    bool unsure = false;
    while (x < a.size() && y < b.size()) {
        const auto left = next_code(a, x);
        const auto right = next_code(b, y);
        if (left == right) continue;
        const auto p = folded(left);
        const auto q = folded(right);
        if (!p || !q) unsure = true;
        else if (*p != *q) same = false;
        if (!same && !unsure) return false; // 前面都是说得准的字,到这里不同就是不同
        if (unsure) throw Unsupported{};
    }
    // 多出来的部分可能是附加符号。
    const auto rest = x < a.size() ? a.substr(x) : b.substr(y);
    if (rest.empty()) return true;
    std::size_t at = 0;
    if (!folded(next_code(rest, at))) throw Unsupported{};
    return false;
}

int compare(const CellValue& a, const CellValue& b, bool ordered) {
    const auto type = [](const CellValue& value) { return value.kind == Kind::Number ? 0 : value.kind == Kind::Text ? 1 : 2; };
    // 空格子照对方的类型算。
    const auto filled = [](const CellValue& value, const CellValue& other) {
        if (value.kind != Kind::Blank) return value;
        return other.kind == Kind::Text ? CellValue::of_text({}) : other.kind == Kind::Bool ? CellValue::of_bool(false) : CellValue::of_number(0);
    };
    if (a.kind == Kind::Blank || b.kind == Kind::Blank) {
        if (a.kind == b.kind) return 0;
        return compare(filled(a, b), filled(b, a), ordered);
    }
    if (type(a) != type(b)) return type(a) < type(b) ? -1 : 1;
    if (a.kind == Kind::Text) {
        if (same_text(a.text, b.text)) return 0;
        if (!ordered) return 1;
        if (a.text.empty() || b.text.empty()) return a.text.empty() ? -1 : 1;
        throw Unsupported{}; // 文字的先后随语言变
    }
    if (a.number == b.number) return 0;
    if (std::fabs(a.number - b.number) <= 1e-13 * std::max(std::fabs(a.number), std::fabs(b.number)) &&
        fifteen_digits(a.number) == fifteen_digits(b.number)) return 0;
    return a.number < b.number ? -1 : 1;
}

double date_number(double year, double month, double day) {
    const double y = std::trunc(year);
    const double m = std::trunc(month);
    const double d = std::trunc(day);
    if (y < 0 || y > 9999) throw ExcelError{"#NUM!"};
    if (std::fabs(m) > 1e6 || std::fabs(d) > 1e7) throw Unsupported{};
    const auto months = static_cast<long long>(y < 1900 ? y + 1900 : y) * 12 + static_cast<long long>(m) - 1;
    const auto start = days_from_civil(months / 12, static_cast<int>(months % 12) + 1, 1) - days_from_civil(1899, 12, 30);
    const double out = static_cast<double>(start <= 60 ? start - 1 : start) + d - 1; // 1900 年多一个 2 月 29 日
    if (out < 0 || out > kLastDate) throw ExcelError{"#NUM!"};
    return out;
}

DateParts date_parts(double serial) {
    if (serial < 0 || serial >= kLastDate + 1) throw ExcelError{"#NUM!"};
    const double days = std::floor(serial);
    if (serial - days > 0.99999) throw Unsupported{}; // 差不到一秒就算第二天
    if (days == 0) return {1900, 1, 0};
    if (days == 60) return {1900, 2, 29};
    const auto civil = civil_from_days(static_cast<long long>(days) + (days < 60 ? 1 : 0) + days_from_civil(1899, 12, 30));
    return {static_cast<int>(civil.year), civil.month, civil.day};
}

TextPattern::TextPattern(const std::string& text) : text_(text) {
    if (text.find_first_of("*?~") == std::string::npos) return;
    bool literal = false;
    for (std::size_t at = 0; at < text.size();) {
        const auto code = next_code(text, at);
        if (!literal && code == '~') {
            if (at >= text.size() || !(text[at] == '*' || text[at] == '?' || text[at] == '~')) throw Unsupported{};
            literal = true;
            continue;
        }
        Piece piece;
        if (!literal && code == '*') piece.kind = Piece::Kind::Many;
        else if (!literal && code == '?') piece.kind = Piece::Kind::One;
        else if (const auto letter = folded(code)) piece.letter = *letter;
        else throw Unsupported{};
        pieces_.push_back(piece);
        literal = false;
    }
}

bool TextPattern::matches(const std::string& text) const {
    if (pieces_.empty()) return same_text(text_, text);
    std::u32string letters;
    for (std::size_t at = 0; at < text.size();) {
        const auto code = next_code(text, at);
        const auto letter = folded(code);
        if (!letter) throw Unsupported{};
        letters += *letter;
    }
    std::size_t at = 0;
    std::size_t piece = 0;
    std::size_t star = pieces_.size();
    std::size_t retry = 0;
    while (at < letters.size()) {
        if (piece < pieces_.size() && pieces_[piece].kind == Piece::Kind::Many) {
            star = piece++;
            retry = at;
        } else if (piece < pieces_.size() && (pieces_[piece].kind == Piece::Kind::One || pieces_[piece].letter == letters[at])) {
            ++piece;
            ++at;
        } else if (star < pieces_.size()) {
            piece = star + 1;
            at = ++retry;
        } else return false;
    }
    while (piece < pieces_.size() && pieces_[piece].kind == Piece::Kind::Many) ++piece;
    return piece == pieces_.size();
}

Criterion::Criterion(const CellValue& wanted) : wanted_(wanted) {
    if (wanted.kind == Kind::Error || wanted.kind == Kind::Formula) throw Unsupported{};
    if (wanted.kind == Kind::Blank) wanted_ = CellValue::of_number(0);
    if (wanted.kind != Kind::Text) return;
    static constexpr std::array<std::pair<std::string_view, Test>, 6> kTests{{{"<>", Test::NotEqual}, {"<=", Test::LessEqual}, {">=", Test::GreaterEqual},
        {"<", Test::Less}, {">", Test::Greater}, {"=", Test::Equal}}};
    std::string rest = wanted.text;
    bool written = false;
    for (const auto& [sign, test] : kTests) {
        if (rest.rfind(sign, 0) != 0) continue;
        test_ = test;
        rest.erase(0, sign.size());
        written = true;
        break;
    }
    if (rest.empty()) {
        if (test_ != Test::Equal && test_ != Test::NotEqual) throw Unsupported{};
        test_ = test_ == Test::NotEqual ? Test::NotBlank : written ? Test::Blank : Test::BlankOrEmpty;
        return;
    }
    if (rest[0] == '#' || rest.find("~~") != std::string::npos) throw Unsupported{};
    if (same_text(rest, "TRUE") || same_text(rest, "FALSE")) {
        wanted_ = CellValue::of_bool(same_text(rest, "TRUE"));
    } else {
        double number = 0;
        switch (read_number(rest, number)) {
        case Reading::Number: wanted_ = CellValue::of_number(number); break;
        case Reading::Text: wanted_ = CellValue::of_text(rest); break;
        case Reading::Unsure: throw Unsupported{};
        }
    }
    if (wanted_.kind != Kind::Number && test_ != Test::Equal && test_ != Test::NotEqual) throw Unsupported{};
    if (wanted_.kind == Kind::Text) pattern_ = TextPattern(rest);
}

bool Criterion::matches(const CellValue& cell) const {
    switch (test_) {
    case Test::Blank: return cell.kind == Kind::Blank;
    case Test::BlankOrEmpty: return cell.kind == Kind::Blank || (cell.kind == Kind::Text && cell.text.empty());
    case Test::NotBlank: return cell.kind != Kind::Blank;
    default: break;
    }
    if (wanted_.kind == Kind::Text) return (cell.kind == Kind::Text && pattern_.matches(cell.text)) == (test_ == Test::Equal);
    if (cell.kind != wanted_.kind) {
        if (test_ != Test::Equal) return test_ == Test::NotEqual;
        // 写成文字的数字也算相等,「不等于」却不管它。
        if (wanted_.kind != Kind::Number || cell.kind != Kind::Text) return false;
        double number = 0;
        const auto reading = read_number(cell.text, number);
        if (reading == Reading::Unsure) throw Unsupported{};
        return reading == Reading::Number && compare(wanted_, CellValue::of_number(number), false) == 0;
    }
    const int order = compare(cell, wanted_, true);
    // 只差在 15 位以后的两个数谁大谁小,没有核对过。
    if (order == 0 && cell.number != wanted_.number && test_ != Test::Equal && test_ != Test::NotEqual) throw Unsupported{};
    switch (test_) {
    case Test::Equal: return order == 0;
    case Test::NotEqual: return order != 0;
    case Test::Less: return order < 0;
    case Test::LessEqual: return order <= 0;
    case Test::Greater: return order > 0;
    default: return order >= 0;
    }
}

} // namespace acecode::documents::calc
