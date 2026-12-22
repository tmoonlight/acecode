#pragma once

// 算常用公式的结果(docs/documents.md)。支持的函数都逐个与真 Excel 比对过;
// 拿不准的一律说算不了,让 Excel 打开时去算,绝不给出可能不对的数字。

#include "formula_links.hpp"
#include "sheet_write.hpp"

#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace acecode::documents {

class FormulaCalculator {
public:
    // changes 是还没写回的修改,stale 是受它们影响的公式格(FormulaLinks::affected 的结果)。两者都要活到算完。
    FormulaCalculator(const Workbook& workbook, const std::map<int, CellChanges>& changes, const std::vector<SheetCellAt>& stale);
    ~FormulaCalculator();

    // 一格公式的结果;它或它用到的公式有一处算不了就返回 nullopt。
    std::optional<CellValue> result(const SheetCellAt& at);

private:
    class Engine;
    std::unique_ptr<Engine> engine_;
};

} // namespace acecode::documents
