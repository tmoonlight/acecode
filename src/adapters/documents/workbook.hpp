#pragma once

// 一份 .xlsx / .xlsm 的结构:工作表、名称、表格、数据透视表占的地方、共享文字(docs/documents.md)。

#include "cell_styles.hpp"
#include "cell_value.hpp"
#include "ooxml/package.hpp"
#include "sheet_scan.hpp"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace acecode::documents {

using namespace acecode::ooxml;

struct WorkbookSheet {
    std::string name;
    std::string part;
    bool hidden = false;
    bool worksheet = true;   // 图表工作表没有单元格
};

struct WorkbookName {
    std::string name;
    int sheet = -1;          // 只在这张工作表里有效;-1 是整个工作簿
    std::string formula;
};

struct WorkbookTable {
    std::string part;
    int sheet = -1;
    std::string name;
    CellRange range;
    int header_rows = 1;
    int totals_rows = 0;
    std::vector<std::string> columns;
};

struct WorkbookPivot {
    int sheet = -1;
    CellRange range;
};

class Workbook {
public:
    static std::unique_ptr<Workbook> load(const Package& package, std::string* error);

    const std::string& part() const { return part_; }
    const std::vector<WorkbookSheet>& sheets() const { return sheets_; }
    const std::vector<WorkbookName>& names() const { return names_; }
    const std::vector<WorkbookTable>& tables() const { return tables_; }
    const std::vector<WorkbookPivot>& pivots() const { return pivots_; }
    bool date1904() const { return date1904_; }
    bool uses_shown_precision() const { return shown_precision_; }   // 以显示的精度计算
    int external_count() const { return external_count_; }

    int find_sheet(const std::string& name) const;      // 不分大小写,没有返回 -1
    const WorkbookTable* find_table(const std::string& name) const;
    const WorkbookTable* table_at(int sheet, CellAt at) const;
    // 用到时才读。读不了时返回空指针,error 写原因。
    const Sheet* sheet(int index, std::string* error = nullptr) const;
    StyleBook& styles() const { return *styles_; }

    // 单元格里的值;公式格给的是上次算出的结果,没有结果时是 Blank。
    CellValue value(const Sheet& sheet, const SheetCell& cell) const;
    // 公式的原文(不带等号,新函数去掉前缀);共享公式换算到这一格。不是公式返回空串。
    std::string formula(const Sheet& sheet, const SheetCell& cell) const;
    // 共享公式这一组写着原文的那一格;组号可以重复用,认前面最近的一个。找不到返回空指针。
    const SheetCell* shared_master(const Sheet& sheet, const SheetCell& cell) const;

private:
    const std::string& shared_text(int index) const;

    const Package* package_ = nullptr;
    std::string part_;
    std::string strings_part_;
    std::vector<WorkbookSheet> sheets_;
    std::vector<WorkbookName> names_;
    std::vector<WorkbookTable> tables_;
    std::vector<WorkbookPivot> pivots_;
    bool date1904_ = false;
    bool shown_precision_ = false;
    int external_count_ = 0;
    mutable std::vector<std::unique_ptr<Sheet>> parsed_;
    mutable std::optional<std::vector<std::string>> strings_;
    mutable std::map<const Sheet*, std::map<int, std::vector<const SheetCell*>>> shared_; // 共享公式组号 → 写着原文的格子
    std::unique_ptr<StyleBook> styles_;
};

// 不分大小写比较(只管英文字母,与工作表名、表格名、函数名的规则够用)。
bool same_name(std::string_view a, std::string_view b);

// 不是工作簿时返回空指针,error 写原因。
std::unique_ptr<Package> open_workbook(std::string bytes, std::string* error);

// 一条带格式的文字(<si>、<is>、备注的 <text>)里显示的内容:拼起各段 <t>,注音不算。
std::string rich_text(std::string_view xml);

} // namespace acecode::documents
