#pragma once

// 工作表的列宽和行高(docs/documents.md)。只改写动到的列和行,其余内容逐字节照抄。

#include "sheet_scan.hpp"

#include <map>
#include <string>

namespace acecode::documents {

// 文件里的原文;没写就是空串。
struct SheetSize {
    std::string value;   // 列宽以字符为单位,行高以磅为单位
    std::string custom;  // "1" 是人定的,不随内容变
    bool operator==(const SheetSize& other) const { return value == other.value && custom == other.custom; }
    bool operator!=(const SheetSize& other) const { return !(*this == other); }
};

struct SheetSizes {
    std::map<int, SheetSize> columns;
    std::map<int, SheetSize> rows;
};

// 写了宽度的列、写了高度的行。
SheetSizes sheet_sizes(const Sheet& sheet);

// 换上 changes 里的列宽和行高,空的是去掉。xml 是整张工作表。
std::string write_sheet_sizes(std::string xml, const SheetSizes& changes);

} // namespace acecode::documents
