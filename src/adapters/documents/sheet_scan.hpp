#pragma once

// 一张工作表的 XML:单元格只记位置,不建树(docs/documents.md)。
//
// sheetData 之外的部分(列宽、合并、批注引用……)不大,单独解析成 frame()。

#include "cell_address.hpp"
#include "ooxml/xml_spans.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace acecode::documents {

struct SheetCell {
    enum class Type : std::uint8_t { Number, Shared, Text, Inline, Bool, Error, Date };
    enum class Formula : std::uint8_t { None, Plain, Shared, Array, DataTable };
    CellAt at;
    std::uint32_t begin = 0;          // 整个 <c>
    std::uint32_t open_end = 0;
    std::uint32_t end = 0;
    std::uint32_t formula_begin = 0;  // 整个 <f>,没有是 0
    std::uint32_t formula_end = 0;
    std::uint32_t value_begin = 0;    // 整个 <v> 或 <is>,没有是 0
    std::uint32_t value_end = 0;
    int style = 0;
    int shared = -1;                  // 共享公式的组号
    Type type = Type::Number;
    Formula formula = Formula::None;
    bool addressed = false;           // 写了 r;没写的按前一格往后数

    bool empty() const { return !formula_end && !value_end; }
};

struct SheetRow {
    int number = 0;
    std::uint32_t begin = 0;
    std::uint32_t open_end = 0;
    std::uint32_t close_begin = 0;    // 自闭合时等于 open_end
    std::uint32_t end = 0;
    int style = 0;                    // 整行的格式,新单元格沿用;0 表示没有
    std::size_t first_cell = 0;
    std::size_t cell_count = 0;
    bool addressed = false;
};

class Sheet {
public:
    // 太大、不成对或单元格不按顺序时返回 nullopt。
    static std::optional<Sheet> parse(std::string xml, std::string* error = nullptr);

    const std::string& text() const { return *text_; }
    const std::string& prefix() const { return prefix_; }          // 元素名前缀,多数是空串
    const std::vector<SheetRow>& rows() const { return rows_; }
    const std::vector<SheetCell>& cells() const { return cells_; }
    const SheetCell* find(CellAt at) const;
    // 区域里的格子,按行列顺序。
    std::vector<const SheetCell*> within(const CellRange& range) const;
    // 有内容的格子占的范围;一个都没有时返回 nullopt。
    std::optional<CellRange> used() const;

    std::string_view raw_value(const SheetCell& cell) const;       // <v> 里的原文
    std::string_view raw_formula(const SheetCell& cell) const;     // <f> 里的原文
    std::string formula_attribute(const SheetCell& cell, std::string_view name) const;
    // 数组公式、模拟运算表占的整片;别的是它自己。
    CellRange output(const SheetCell& cell) const;

    // sheetData 换成空元素之后的其余部分,以及其中的位置对应原文的哪里。
    const ooxml::XmlDocument& frame() const { return *frame_; }
    std::size_t from_frame(std::size_t at) const { return at <= data_begin_ ? at : at - frame_data_size_ + (data_end_ - data_begin_); }
    std::vector<CellRange> merged() const;
    int column_style(int column) const;

    std::size_t data_begin() const { return data_begin_; }         // 整个 sheetData
    std::size_t data_open_end() const { return data_open_end_; }
    std::size_t data_close_begin() const { return data_close_begin_; }
    std::size_t data_end() const { return data_end_; }

private:
    std::unique_ptr<std::string> text_;
    std::unique_ptr<ooxml::XmlDocument> frame_;
    std::string prefix_;
    std::vector<SheetRow> rows_;
    std::vector<SheetCell> cells_;
    std::size_t data_begin_ = 0;
    std::size_t data_open_end_ = 0;
    std::size_t data_close_begin_ = 0;
    std::size_t data_end_ = 0;
    std::size_t frame_data_size_ = 0;
};

} // namespace acecode::documents
