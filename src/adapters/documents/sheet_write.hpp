#pragma once

// 把改过的格子写回工作表 XML(docs/documents.md)。没改的格子、行和其余内容逐字节照抄。

#include "cell_value.hpp"
#include "sheet_scan.hpp"

#include <map>
#include <optional>
#include <string>

namespace acecode::documents {

struct CellChange {
    std::optional<CellValue> value;      // 新内容;Blank 是清空。Formula 的 text 是文件写法
    std::optional<int> style;
    std::optional<std::string> formula;  // 整个 <f> 元素换成这个(共享公式换首格)
    std::optional<CellValue> result;     // 公式的结果,value 和 raw 是公式时也用;Blank 是去掉旧结果,等打开时重算
    std::optional<std::string> raw;      // 整个 <c> 元素换成这个(撤销),空串是去掉;有它时只看 result
    bool empty() const { return !value && !style && !formula && !result && !raw; }
    bool new_content() const { return value || raw; }
};

using CellChanges = std::map<CellAt, CellChange>;

std::string write_cells(const Sheet& sheet, const CellChanges& changes);

} // namespace acecode::documents
