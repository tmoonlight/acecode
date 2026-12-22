#include "cell_value.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <nlohmann/json.hpp>
#include <vector>

namespace acecode::documents {
namespace {

using Shape = CellValue::Shape;
using Kind = CellValue::Kind;

constexpr double kSecondsPerDay = 86400.0;

bool is_digit(char c) { return c >= '0' && c <= '9'; }

std::string trimmed(const std::string& text) {
    const auto begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return {};
    return text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
}

// 公历日期与天数互换(1970-01-01 是 0)。
long long days_from_civil(long long year, int month, int day) {
    year -= month <= 2;
    const long long era = (year >= 0 ? year : year - 399) / 400;
    const auto of_era = static_cast<long long>(year - era * 400);
    const long long of_year = (153LL * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    return era * 146097 + of_era * 365 + of_era / 4 - of_era / 100 + of_year - 719468;
}

struct Civil {
    long long year;
    int month;
    int day;
};
Civil civil_from_days(long long days) {
    days += 719468;
    const long long era = (days >= 0 ? days : days - 146096) / 146097;
    const long long of_era = days - era * 146097;
    const long long year = (of_era - of_era / 1460 + of_era / 36524 - of_era / 146096) / 365;
    const long long of_year = of_era - (365 * year + year / 4 - year / 100);
    const long long m = (5 * of_year + 2) / 153;
    const int month = static_cast<int>(m < 10 ? m + 3 : m - 9);
    return {year + era * 400 + (month <= 2), month, static_cast<int>(of_year - (153 * m + 2) / 5 + 1)};
}

int month_days(long long year, int month) {
    static constexpr std::array<int, 12> kDays{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return month == 2 && leap ? 29 : kDays[static_cast<std::size_t>(month) - 1];
}

std::optional<double> date_serial(long long year, int month, int day, bool date1904) {
    if (month < 1 || month > 12 || day < 1 || year > 9999 || day > month_days(year, month)) return std::nullopt;
    const auto days = days_from_civil(year, month, day);
    if (date1904) {
        const auto serial = days - days_from_civil(1904, 1, 1);
        return serial < 0 ? std::nullopt : std::optional<double>(static_cast<double>(serial));
    }
    // Excel 把 1900 年当成闰年,3 月之前的序号少一天。
    const auto serial = days - days_from_civil(1899, 12, 30);
    if (serial < 2) return std::nullopt;
    return static_cast<double>(serial <= 60 ? serial - 1 : serial);
}

// 从 at 起读 min 到 max 位数字。
bool digits(const std::string& text, std::size_t& at, int min, int max, int& value) {
    int count = 0;
    value = 0;
    while (at < text.size() && is_digit(text[at]) && count < max) {
        value = value * 10 + (text[at++] - '0');
        ++count;
    }
    return count >= min;
}

// 13:45 或 13:45:30,读到结尾才算。
std::optional<double> clock(const std::string& text, std::size_t at) {
    int hour = 0;
    int minute = 0;
    int second = 0;
    if (!digits(text, at, 1, 2, hour) || at >= text.size() || text[at++] != ':' || !digits(text, at, 2, 2, minute)) return std::nullopt;
    if (at < text.size()) {
        if (text[at++] != ':' || !digits(text, at, 2, 2, second)) return std::nullopt;
        if (at < text.size() && text[at] == '.') {
            ++at;
            while (at < text.size() && is_digit(text[at])) ++at; // 毫秒不要
        }
    }
    if (at != text.size() || hour > 23 || minute > 59 || second > 59) return std::nullopt;
    return (hour * 3600 + minute * 60 + second) / kSecondsPerDay;
}

// loose:也认 2026/12/22 和不补零的写法。
std::optional<CellValue> date_value(const std::string& text, bool date1904, bool loose) {
    if (const auto time = clock(text, 0); time && (loose || text.size() >= 5)) return CellValue::of_number(*time, Shape::Time);
    std::size_t at = 0;
    int year = 0;
    int month = 0;
    int day = 0;
    if (!digits(text, at, 4, 4, year) || at >= text.size()) return std::nullopt;
    const char separator = text[at++];
    if (separator != '-' && !(loose && separator == '/')) return std::nullopt;
    if (!digits(text, at, loose ? 1 : 2, 2, month) || at >= text.size() || text[at++] != separator) return std::nullopt;
    if (!digits(text, at, loose ? 1 : 2, 2, day)) return std::nullopt;
    const auto date = date_serial(year, month, day, date1904);
    if (!date) return std::nullopt;
    if (at == text.size()) return CellValue::of_number(*date, Shape::Date);
    if (text[at] != ' ' && text[at] != 'T') return std::nullopt;
    const auto time = clock(text, at + 1);
    if (!time) return std::nullopt;
    return CellValue::of_number(*date + *time, Shape::DateTime);
}

// 1,234.50、-12、(5)、12%、1e3、¥12。
std::optional<CellValue> number_value(std::string text) {
    bool negative = false;
    if (text.size() > 2 && text.front() == '(' && text.back() == ')') {
        negative = true;
        text = text.substr(1, text.size() - 2);
    }
    bool percent = false;
    if (!text.empty() && text.back() == '%') {
        percent = true;
        text.pop_back();
    }
    std::size_t at = 0;
    if (at < text.size() && (text[at] == '-' || text[at] == '+')) {
        negative = negative != (text[at] == '-');
        ++at;
    }
    std::string plain;
    bool grouped = false;
    std::size_t since_comma = 0;
    std::size_t whole = 0;
    for (; at < text.size() && (is_digit(text[at]) || text[at] == ','); ++at) {
        if (text[at] == ',') {
            if (!whole || (grouped && since_comma != 3)) return std::nullopt;
            grouped = true;
            since_comma = 0;
            continue;
        }
        plain += text[at];
        ++whole;
        ++since_comma;
    }
    if (grouped && since_comma != 3) return std::nullopt;
    std::size_t decimals = 0;
    if (at < text.size() && text[at] == '.') {
        plain += '.';
        for (++at; at < text.size() && is_digit(text[at]); ++at, ++decimals) plain += text[at];
    }
    if (!whole && !decimals) return std::nullopt;
    if (at < text.size() && (text[at] == 'e' || text[at] == 'E')) {
        auto exponent = at + 1;
        if (exponent < text.size() && (text[exponent] == '+' || text[exponent] == '-')) ++exponent;
        if (exponent >= text.size() || !is_digit(text[exponent])) return std::nullopt;
        for (; at < text.size() && (at < exponent || is_digit(text[at])); ++at) plain += text[at];
    }
    if (at != text.size()) return std::nullopt;
    double value = std::strtod(plain.c_str(), nullptr);
    if (!std::isfinite(value)) return std::nullopt;
    if (percent) value /= 100;
    if (negative) value = -value;
    const auto shape = percent ? (decimals ? Shape::PercentCents : Shape::Percent)
                     : grouped ? (decimals ? Shape::ThousandsCents : Shape::Thousands) : Shape::Plain;
    return CellValue::of_number(value, shape);
}

std::string upper(std::string text) {
    for (auto& c : text) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return text;
}

bool is_error_text(const std::string& text) {
    static const std::vector<std::string> known{"#NULL!", "#DIV/0!", "#VALUE!", "#REF!", "#NAME?", "#NUM!", "#N/A"};
    return std::find(known.begin(), known.end(), text) != known.end();
}

int hex_digit(char c) {
    if (is_digit(c)) return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// 从 at 起是不是 _xHHHH_;是就返回码点。
int escaped_code(const std::string& text, std::size_t at) {
    if (at + 7 > text.size() || text[at] != '_' || text[at + 1] != 'x' || text[at + 6] != '_') return -1;
    int code = 0;
    for (std::size_t i = at + 2; i < at + 6; ++i) {
        const int digit = hex_digit(text[i]);
        if (digit < 0) return -1;
        code = code * 16 + digit;
    }
    return code;
}

} // namespace

CellValue CellValue::of_number(double value, Shape shape) {
    CellValue out;
    out.kind = Kind::Number;
    out.number = value;
    out.shape = shape;
    return out;
}
CellValue CellValue::of_text(std::string value) {
    CellValue out;
    out.kind = Kind::Text;
    out.text = std::move(value);
    return out;
}
CellValue CellValue::of_bool(bool value) {
    CellValue out;
    out.kind = Kind::Bool;
    out.number = value ? 1 : 0;
    return out;
}
CellValue CellValue::of_error(std::string value) {
    CellValue out;
    out.kind = Kind::Error;
    out.text = std::move(value);
    return out;
}
bool CellValue::operator==(const CellValue& other) const {
    return kind == other.kind && number == other.number && text == other.text;
}

std::string exact_number(double value) {
    char buffer[40];
    for (const int precision : {15, 16, 17}) {
        std::snprintf(buffer, sizeof buffer, "%.*g", precision, value);
        if (std::strtod(buffer, nullptr) == value) break;
    }
    return buffer;
}

std::string shown_number(double value) {
    char buffer[40];
    std::snprintf(buffer, sizeof buffer, "%.15g", value == 0 ? 0.0 : value);
    return buffer;
}

CellValue value_from_json(const nlohmann::json& value, bool date1904) {
    if (value.is_null()) return {};
    if (value.is_boolean()) return CellValue::of_bool(value.get<bool>());
    if (value.is_number()) return CellValue::of_number(value.get<double>());
    auto text = value.get<std::string>();
    if (text.empty()) return {};
    if (text[0] == '\'') return CellValue::of_text(text.substr(1));
    if (text[0] == '=' && text.size() > 1) {
        CellValue out;
        out.kind = Kind::Formula;
        out.text = text.substr(1);
        return out;
    }
    if (const auto date = date_value(text, date1904, false)) return *date;
    return CellValue::of_text(std::move(text));
}

CellValue value_from_typing(std::string text, bool date1904) {
    if (!text.empty() && (text[0] == '\'' || text[0] == '=')) return value_from_json(text, date1904);
    const auto plain = trimmed(text);
    if (plain.empty()) return text.empty() ? CellValue{} : CellValue::of_text(std::move(text));
    if (const auto number = number_value(plain)) return *number;
    if (const auto date = date_value(plain, date1904, true)) return *date;
    const auto big = upper(plain);
    if (big == "TRUE" || big == "FALSE") return CellValue::of_bool(big == "TRUE");
    if (is_error_text(big)) return CellValue::of_error(big);
    return CellValue::of_text(std::move(text));
}

bool is_date_format(const std::string& format) {
    // 去掉引号里的文字、转义字符和方括号([h] 这种累计时间除外)之后还有年月日时分秒的,就是日期时间。
    for (std::size_t at = 0; at < format.size(); ++at) {
        const char c = format[at];
        if (c == ';') return false; // 只看第一段
        if (c == '"') {
            at = format.find('"', at + 1);
            if (at == std::string::npos) return false;
        } else if (c == '\\' || c == '_' || c == '*') {
            ++at;
        } else if (c == '[') {
            const auto close = format.find(']', at);
            if (close == std::string::npos) return false;
            const char first = format[at + 1];
            if (first == 'h' || first == 'H' || first == 'm' || first == 's' || first == 'S') return true;
            at = close;
        } else if (c == 'G' || c == 'g') {
            if (upper(format.substr(at, 7)) == "GENERAL") return false;
        } else if (std::string_view("yYmMdDhHsS").find(c) != std::string_view::npos) {
            return true;
        } else if (c == '0' || c == '#' || c == '?') {
            return false;
        }
    }
    return false;
}

std::optional<std::string> serial_text(double serial, bool date1904, const std::string& format) {
    if (!(serial >= 0) || serial >= 2958466) return std::nullopt;
    auto day = static_cast<long long>(std::floor(serial));
    auto seconds = static_cast<long long>(std::llround((serial - std::floor(serial)) * kSecondsPerDay));
    if (seconds >= 86400) {
        seconds -= 86400;
        ++day;
    }
    const bool elapsed = format.find('[') != std::string::npos && format.find_first_of("yYdD") == std::string::npos;
    char buffer[48];
    if (day == 0 || elapsed) {
        std::snprintf(buffer, sizeof buffer, seconds % 60 ? "%02lld:%02lld:%02lld" : "%02lld:%02lld", seconds / 3600 + day * 24,
                      seconds / 60 % 60, seconds % 60);
        return std::string(buffer);
    }
    Civil date{};
    if (date1904) date = civil_from_days(day + days_from_civil(1904, 1, 1));
    else if (day == 60) date = {1900, 2, 29};
    else date = civil_from_days(day + days_from_civil(1899, 12, 30) + (day < 60 ? 1 : 0));
    std::snprintf(buffer, sizeof buffer, "%04lld-%02d-%02d", date.year, date.month, date.day);
    std::string out = buffer;
    if (seconds) {
        std::snprintf(buffer, sizeof buffer, seconds % 60 ? " %02lld:%02lld:%02lld" : " %02lld:%02lld", seconds / 3600, seconds / 60 % 60, seconds % 60);
        out += buffer;
    }
    return out;
}

std::string described_value(const CellValue& value, bool date1904, const std::string& format) {
    switch (value.kind) {
    case Kind::Blank: return {};
    case Kind::Bool: return value.number != 0 ? "TRUE" : "FALSE";
    case Kind::Error: return value.text;
    case Kind::Formula: return "=" + value.text;
    case Kind::Number:
        if (is_date_format(format)) if (const auto date = serial_text(value.number, date1904, format)) return *date;
        return shown_number(value.number);
    case Kind::Text: break;
    }
    const auto& text = value.text;
    const bool special = text.find_first_of("\n\r\t|\"") != std::string::npos || text.empty() || text.front() == ' ' || text.back() == ' ';
    const auto reading = text.empty() ? CellValue{} : value_from_typing(text, date1904);
    auto out = reading.kind == Kind::Text && reading.text == text ? text : "'" + text;
    return special ? nlohmann::json(out).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) : out;
}

std::string decode_cell_text(const std::string& text) {
    if (text.find("_x") == std::string::npos) return text;
    std::string out;
    for (std::size_t at = 0; at < text.size(); ++at) {
        const int code = escaped_code(text, at);
        if (code < 0) {
            out += text[at];
            continue;
        }
        if (code < 0x80) out += static_cast<char>(code);
        else if (code < 0x800) {
            out += static_cast<char>(0xC0 | (code >> 6));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            out += static_cast<char>(0xE0 | (code >> 12));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        }
        at += 6;
    }
    return out;
}

std::string encode_cell_text(const std::string& text) {
    std::string out;
    for (std::size_t at = 0; at < text.size(); ++at) {
        const auto c = static_cast<unsigned char>(text[at]);
        if (c < 0x20 && c != '\n' && c != '\t') {
            char buffer[12];
            std::snprintf(buffer, sizeof buffer, "_x%04X_", static_cast<unsigned>(c));
            out += buffer;
        } else if (escaped_code(text, at) >= 0) {
            out += "_x005F_"; // 正文里本来就有的 _x0041_ 不能被当成转义
        } else {
            out += text[at];
        }
    }
    return out;
}

} // namespace acecode::documents
