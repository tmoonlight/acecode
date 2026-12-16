#include "mini_toml.hpp"

#include <cctype>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace acecode::migration {

namespace {

using nlohmann::json;

struct TomlError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

bool is_bare_key_char(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    return std::isalnum(u) || c == '_' || c == '-';
}

class Parser {
public:
    explicit Parser(const std::string& text) : s_(text) {}

    json run(std::vector<std::string>* warnings) {
        json root = json::object();
        json* current = &root;
        // UTF-8 BOM
        if (s_.size() >= 3 && static_cast<unsigned char>(s_[0]) == 0xEF &&
            static_cast<unsigned char>(s_[1]) == 0xBB &&
            static_cast<unsigned char>(s_[2]) == 0xBF) {
            i_ = 3;
        }
        while (true) {
            skip_blank_lines();
            if (eof()) break;
            const std::size_t line_start = i_;
            try {
                if (peek() == '[') {
                    current = parse_header(root);
                } else {
                    parse_key_value(*current);
                }
                expect_line_end();
            } catch (const std::exception& e) {
                if (warnings) {
                    warnings->push_back("toml line " + std::to_string(line_number(line_start)) +
                                        ": " + e.what());
                }
                i_ = line_start;
                skip_to_next_line();
                // 表头解析失败时后面的键不能落进上一个表,改写到一个丢弃用的表里。
                if (line_start < s_.size() && s_[line_start] == '[') {
                    discard_ = json::object();
                    current = &discard_;
                }
            }
        }
        return root;
    }

private:
    bool eof() const { return i_ >= s_.size(); }
    char peek(std::size_t offset = 0) const {
        return i_ + offset < s_.size() ? s_[i_ + offset] : '\0';
    }
    bool starts_with(const char* text) const {
        return s_.compare(i_, std::char_traits<char>::length(text), text) == 0;
    }

    int line_number(std::size_t pos) const {
        int line = 1;
        for (std::size_t k = 0; k < pos && k < s_.size(); ++k) {
            if (s_[k] == '\n') ++line;
        }
        return line;
    }

    void skip_spaces() {
        while (!eof() && (peek() == ' ' || peek() == '\t')) ++i_;
    }

    void skip_comment() {
        if (peek() == '#') {
            while (!eof() && peek() != '\n') ++i_;
        }
    }

    void skip_to_next_line() {
        while (!eof() && peek() != '\n') ++i_;
        if (!eof()) ++i_;
    }

    void skip_blank_lines() {
        while (!eof()) {
            skip_spaces();
            skip_comment();
            if (peek() == '\r') ++i_;
            if (peek() == '\n') {
                ++i_;
                continue;
            }
            break;
        }
    }

    // 数组和行内表里允许换行与注释。
    void skip_whitespace_and_comments() {
        while (!eof()) {
            const char c = peek();
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++i_;
            } else if (c == '#') {
                skip_comment();
            } else {
                break;
            }
        }
    }

    void expect_line_end() {
        skip_spaces();
        skip_comment();
        if (peek() == '\r') ++i_;
        if (eof()) return;
        if (peek() != '\n') throw TomlError("unexpected trailing characters");
        ++i_;
    }

    std::string parse_simple_key() {
        const char c = peek();
        if (c == '"') {
            if (starts_with("\"\"\"")) throw TomlError("multiline string cannot be a key");
            return parse_basic_string();
        }
        if (c == '\'') {
            if (starts_with("'''")) throw TomlError("multiline string cannot be a key");
            return parse_literal_string();
        }
        const std::size_t start = i_;
        while (!eof() && is_bare_key_char(peek())) ++i_;
        if (start == i_) throw TomlError("expected key");
        return s_.substr(start, i_ - start);
    }

    std::vector<std::string> parse_key_path() {
        std::vector<std::string> keys;
        skip_spaces();
        keys.push_back(parse_simple_key());
        while (true) {
            skip_spaces();
            if (peek() != '.') break;
            ++i_;
            skip_spaces();
            keys.push_back(parse_simple_key());
        }
        return keys;
    }

    // 沿键路径找到(必要时创建)子表;遇到表数组时取最后一个元素,与 TOML 规则一致。
    static json* descend(json& table, const std::string& key) {
        json& child = table[key];
        if (child.is_null()) child = json::object();
        if (child.is_array()) {
            if (child.empty() || !child.back().is_object()) {
                throw TomlError("key '" + key + "' is not a table");
            }
            return &child.back();
        }
        if (!child.is_object()) throw TomlError("key '" + key + "' is not a table");
        return &child;
    }

    json* parse_header(json& root) {
        const bool array_table = starts_with("[[");
        i_ += array_table ? 2 : 1;
        const auto keys = parse_key_path();
        skip_spaces();
        if (array_table) {
            if (!starts_with("]]")) throw TomlError("expected ]]");
            i_ += 2;
        } else {
            if (peek() != ']') throw TomlError("expected ]");
            ++i_;
        }
        json* node = &root;
        for (std::size_t k = 0; k + 1 < keys.size(); ++k) node = descend(*node, keys[k]);
        const std::string& last = keys.back();
        if (array_table) {
            json& arr = (*node)[last];
            if (arr.is_null()) arr = json::array();
            if (!arr.is_array()) throw TomlError("key '" + last + "' is not an array of tables");
            arr.push_back(json::object());
            return &arr.back();
        }
        return descend(*node, last);
    }

    void parse_key_value(json& table) {
        const auto keys = parse_key_path();
        skip_spaces();
        if (peek() != '=') throw TomlError("expected =");
        ++i_;
        skip_spaces();
        json value = parse_value();
        json* node = &table;
        for (std::size_t k = 0; k + 1 < keys.size(); ++k) node = descend(*node, keys[k]);
        (*node)[keys.back()] = std::move(value);
    }

    json parse_value() {
        const char c = peek();
        if (c == '"') {
            if (starts_with("\"\"\"")) return parse_multiline_basic_string();
            return parse_basic_string();
        }
        if (c == '\'') {
            if (starts_with("'''")) return parse_multiline_literal_string();
            return parse_literal_string();
        }
        if (c == '[') return parse_array();
        if (c == '{') return parse_inline_table();
        return parse_scalar();
    }

    void parse_escape(std::string& out) {
        ++i_;  // backslash
        if (eof()) throw TomlError("unterminated escape");
        const char e = peek();
        ++i_;
        switch (e) {
            case 'b': out.push_back('\b'); return;
            case 't': out.push_back('\t'); return;
            case 'n': out.push_back('\n'); return;
            case 'f': out.push_back('\f'); return;
            case 'r': out.push_back('\r'); return;
            case 'e': out.push_back('\x1b'); return;
            case '"': out.push_back('"'); return;
            case '\\': out.push_back('\\'); return;
            case 'u':
            case 'U': {
                const std::size_t len = e == 'u' ? 4 : 8;
                if (i_ + len > s_.size()) throw TomlError("short unicode escape");
                std::uint32_t cp = 0;
                for (std::size_t k = 0; k < len; ++k) {
                    const char h = s_[i_ + k];
                    cp <<= 4;
                    if (h >= '0' && h <= '9') cp |= static_cast<std::uint32_t>(h - '0');
                    else if (h >= 'a' && h <= 'f') cp |= static_cast<std::uint32_t>(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') cp |= static_cast<std::uint32_t>(h - 'A' + 10);
                    else throw TomlError("bad unicode escape");
                }
                i_ += len;
                append_utf8(out, cp);
                return;
            }
            default:
                throw TomlError("unknown escape");
        }
    }

    std::string parse_basic_string() {
        ++i_;  // opening quote
        std::string out;
        while (true) {
            if (eof() || peek() == '\n') throw TomlError("unterminated string");
            const char c = peek();
            if (c == '"') {
                ++i_;
                return out;
            }
            if (c == '\\') {
                parse_escape(out);
                continue;
            }
            out.push_back(c);
            ++i_;
        }
    }

    std::string parse_literal_string() {
        ++i_;
        const std::size_t start = i_;
        while (!eof() && peek() != '\'' && peek() != '\n') ++i_;
        if (eof() || peek() != '\'') throw TomlError("unterminated literal string");
        std::string out = s_.substr(start, i_ - start);
        ++i_;
        return out;
    }

    void trim_leading_newline() {
        if (starts_with("\r\n")) i_ += 2;
        else if (peek() == '\n') ++i_;
    }

    std::string parse_multiline_basic_string() {
        i_ += 3;
        trim_leading_newline();
        std::string out;
        while (true) {
            if (eof()) throw TomlError("unterminated multiline string");
            if (starts_with("\"\"\"")) {
                // 收尾的 """ 前最多还能紧跟两个引号,它们属于内容。
                std::size_t quotes = 0;
                while (peek(quotes) == '"') ++quotes;
                if (quotes > 5) throw TomlError("too many quotes");
                out.append(quotes - 3, '"');
                i_ += quotes;
                return out;
            }
            const char c = peek();
            if (c == '\\') {
                // 行尾反斜杠:吞掉换行和下一行开头的空白。
                std::size_t k = i_ + 1;
                while (k < s_.size() && (s_[k] == ' ' || s_[k] == '\t')) ++k;
                if (k < s_.size() && (s_[k] == '\n' || s_[k] == '\r')) {
                    i_ = k;
                    while (!eof() && (peek() == ' ' || peek() == '\t' ||
                                      peek() == '\r' || peek() == '\n')) {
                        ++i_;
                    }
                    continue;
                }
                parse_escape(out);
                continue;
            }
            out.push_back(c);
            ++i_;
        }
    }

    std::string parse_multiline_literal_string() {
        i_ += 3;
        trim_leading_newline();
        const std::size_t start = i_;
        const std::size_t end = s_.find("'''", i_);
        if (end == std::string::npos) throw TomlError("unterminated multiline literal string");
        // 结尾的 '''' / ''''' 里多出来的引号属于内容。
        std::size_t quotes = 0;
        while (end + quotes < s_.size() && s_[end + quotes] == '\'') ++quotes;
        if (quotes > 5) throw TomlError("too many quotes");
        std::string out = s_.substr(start, end - start + (quotes - 3));
        i_ = end + quotes;
        return out;
    }

    json parse_array() {
        ++i_;
        json arr = json::array();
        while (true) {
            skip_whitespace_and_comments();
            if (eof()) throw TomlError("unterminated array");
            if (peek() == ']') {
                ++i_;
                return arr;
            }
            arr.push_back(parse_value());
            skip_whitespace_and_comments();
            if (peek() == ',') {
                ++i_;
                continue;
            }
            if (peek() == ']') {
                ++i_;
                return arr;
            }
            throw TomlError("expected , or ] in array");
        }
    }

    json parse_inline_table() {
        ++i_;
        json table = json::object();
        skip_whitespace_and_comments();
        if (peek() == '}') {
            ++i_;
            return table;
        }
        while (true) {
            skip_whitespace_and_comments();
            const auto keys = parse_key_path();
            skip_spaces();
            if (peek() != '=') throw TomlError("expected = in inline table");
            ++i_;
            skip_spaces();
            json value = parse_value();
            json* node = &table;
            for (std::size_t k = 0; k + 1 < keys.size(); ++k) node = descend(*node, keys[k]);
            (*node)[keys.back()] = std::move(value);
            skip_whitespace_and_comments();
            if (peek() == ',') {
                ++i_;
                continue;
            }
            if (peek() == '}') {
                ++i_;
                return table;
            }
            throw TomlError("expected , or } in inline table");
        }
    }

    json parse_scalar() {
        const std::size_t start = i_;
        while (!eof()) {
            const char c = peek();
            if (c == ',' || c == ']' || c == '}' || c == '#' || c == '\r' || c == '\n') break;
            // 日期时间允许中间有一个空格("1979-05-27 07:32:00"),其它值遇到空白就结束。
            if (c == ' ' || c == '\t') {
                const bool date_time = i_ > start && i_ - start == 10 &&
                    s_[start + 4] == '-' && std::isdigit(static_cast<unsigned char>(peek(1)));
                if (!date_time) break;
            }
            ++i_;
        }
        std::string token = s_.substr(start, i_ - start);
        if (token.empty()) throw TomlError("expected value");
        if (token == "true") return true;
        if (token == "false") return false;
        if (token == "inf" || token == "+inf") return std::numeric_limits<double>::infinity();
        if (token == "-inf") return -std::numeric_limits<double>::infinity();
        if (token == "nan" || token == "+nan" || token == "-nan") return nullptr;

        std::string digits;
        digits.reserve(token.size());
        for (char c : token) {
            if (c != '_') digits.push_back(c);
        }
        try {
            std::size_t used = 0;
            if (digits.size() > 2 && digits[0] == '0' &&
                (digits[1] == 'x' || digits[1] == 'o' || digits[1] == 'b')) {
                const int base = digits[1] == 'x' ? 16 : (digits[1] == 'o' ? 8 : 2);
                const long long v = std::stoll(digits.substr(2), &used, base);
                if (used == digits.size() - 2) return v;
            } else {
                const bool looks_float = digits.find_first_of(".eE") != std::string::npos;
                if (!looks_float) {
                    const long long v = std::stoll(digits, &used, 10);
                    if (used == digits.size()) return v;
                } else {
                    const double v = std::stod(digits, &used);
                    if (used == digits.size()) return v;
                }
            }
        } catch (const std::exception&) {
        }
        // 日期时间等无法识别的值按原文保存,迁移只关心字符串和数字。
        const char first = token.front();
        if (std::isdigit(static_cast<unsigned char>(first))) return token;
        throw TomlError("invalid value '" + token + "'");
    }

    const std::string& s_;
    std::size_t i_ = 0;
    json discard_;
};

} // namespace

nlohmann::json parse_toml_document(const std::string& text,
                                   std::vector<std::string>* warnings) {
    Parser parser(text);
    return parser.run(warnings);
}

} // namespace acecode::migration
