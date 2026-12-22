#pragma once

// 单元格地址:A1、$B$2、A1:C9、A:C、2:5。行和列都从 1 数。

#include <optional>
#include <string>
#include <string_view>

namespace acecode::documents {

constexpr int kMaxRow = 1048576;
constexpr int kMaxColumn = 16384;

struct CellAt {
    int row = 0;
    int column = 0;
    bool operator==(const CellAt& other) const { return row == other.row && column == other.column; }
    bool operator<(const CellAt& other) const { return row != other.row ? row < other.row : column < other.column; }
};

struct CellRange {
    CellAt first;
    CellAt last;
    bool contains(CellAt at) const {
        return at.row >= first.row && at.row <= last.row && at.column >= first.column && at.column <= last.column;
    }
    bool overlaps(const CellRange& other) const {
        return first.row <= other.last.row && other.first.row <= last.row && first.column <= other.last.column &&
               other.first.column <= last.column;
    }
    bool single() const { return first == last; }
    long long size() const { return 1LL * (last.row - first.row + 1) * (last.column - first.column + 1); }
};

std::string column_name(int column);                          // 28 → "AB"
std::string cell_name(CellAt at);                             // "AB3"
std::string range_name(const CellRange& range);               // "A1:B2",单个格子只写一个地址
std::optional<int> parse_column(std::string_view text);       // 只收 1 到 3 个字母
std::optional<CellAt> parse_cell(std::string_view text);      // 可以带 $
std::optional<CellRange> parse_range(std::string_view text);  // 整行整列补成最大范围;两角写反了会摆正

} // namespace acecode::documents
