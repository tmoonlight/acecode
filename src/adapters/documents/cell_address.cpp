#include "cell_address.hpp"

#include <algorithm>

namespace acecode::documents {
namespace {

std::string_view without_dollar(std::string_view text) {
    if (!text.empty() && text.front() == '$') text.remove_prefix(1);
    return text;
}

std::optional<int> parse_row(std::string_view text) {
    if (text.empty() || text.size() > 7 || text.front() == '0') return std::nullopt;
    int value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return std::nullopt;
        value = value * 10 + (c - '0');
    }
    return value <= kMaxRow ? std::optional<int>(value) : std::nullopt;
}

} // namespace

std::string column_name(int column) {
    std::string out;
    for (; column > 0; column = (column - 1) / 26) out.insert(out.begin(), static_cast<char>('A' + (column - 1) % 26));
    return out;
}

std::string cell_name(CellAt at) { return column_name(at.column) + std::to_string(at.row); }

std::string range_name(const CellRange& range) {
    if (range.single()) return cell_name(range.first);
    if (range.first.row == 1 && range.last.row == kMaxRow) return column_name(range.first.column) + ":" + column_name(range.last.column);
    if (range.first.column == 1 && range.last.column == kMaxColumn) return std::to_string(range.first.row) + ":" + std::to_string(range.last.row);
    return cell_name(range.first) + ":" + cell_name(range.last);
}

std::optional<int> parse_column(std::string_view text) {
    if (text.empty() || text.size() > 3) return std::nullopt;
    int value = 0;
    for (const char c : text) {
        const char upper = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
        if (upper < 'A' || upper > 'Z') return std::nullopt;
        value = value * 26 + (upper - 'A' + 1);
    }
    return value <= kMaxColumn ? std::optional<int>(value) : std::nullopt;
}

std::optional<CellAt> parse_cell(std::string_view text) {
    text = without_dollar(text);
    std::size_t letters = 0;
    while (letters < text.size() && ((text[letters] >= 'A' && text[letters] <= 'Z') || (text[letters] >= 'a' && text[letters] <= 'z'))) ++letters;
    const auto column = parse_column(text.substr(0, letters));
    const auto row = parse_row(without_dollar(text.substr(letters)));
    if (!column || !row) return std::nullopt;
    return CellAt{*row, *column};
}

std::optional<CellRange> parse_range(std::string_view text) {
    const auto colon = text.find(':');
    if (colon == std::string_view::npos) {
        const auto at = parse_cell(text);
        return at ? std::optional<CellRange>(CellRange{*at, *at}) : std::nullopt;
    }
    const auto left = text.substr(0, colon);
    const auto right = text.substr(colon + 1);
    const auto a = parse_cell(left);
    const auto b = parse_cell(right);
    if (a && b) {
        return CellRange{{std::min(a->row, b->row), std::min(a->column, b->column)}, {std::max(a->row, b->row), std::max(a->column, b->column)}};
    }
    const auto c1 = parse_column(without_dollar(left));
    const auto c2 = parse_column(without_dollar(right));
    if (c1 && c2) return CellRange{{1, std::min(*c1, *c2)}, {kMaxRow, std::max(*c1, *c2)}};
    const auto r1 = parse_row(without_dollar(left));
    const auto r2 = parse_row(without_dollar(right));
    if (r1 && r2) return CellRange{{std::min(*r1, *r2), 1}, {std::max(*r1, *r2), kMaxColumn}};
    return std::nullopt;
}

} // namespace acecode::documents
