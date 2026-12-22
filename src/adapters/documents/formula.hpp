#pragma once

// Excel 公式的语法(docs/documents.md)。
//
// 写进文件的公式有语法错误时 Excel 会说整份文件损坏,所以写之前必须先能解析;
// 找受影响的公式、平移共享公式、计算结果也都从同一棵树出发。

#include "cell_address.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace acecode::documents {

// 一处引用。范围的两角分别记着行、列是不是绝对的($)。
struct FormulaRef {
    std::string workbook;     // 外部工作簿的编号或名字,空表示本工作簿
    std::string sheet;        // 空表示公式所在的工作表
    std::string last_sheet;   // 三维引用(一月:三月!A1)的后一张
    CellRange range;
    bool whole_columns = false;
    bool whole_rows = false;
    bool fixed_row[2] = {false, false};
    bool fixed_column[2] = {false, false};
    bool single = true;       // 写的是一个格子而不是 A1:A1
    std::size_t begin = 0;    // 地址部分(不含工作表名)在公式里的位置
    std::size_t end = 0;
};

struct FormulaNode {
    enum class Kind { Number, Text, Bool, Error, Reference, Name, Table, Function, Prefix, Percent, Spill, Binary, Array, Missing };
    Kind kind = Kind::Missing;
    double number = 0;                  // Number;Bool 用 0 / 1;Array 是列数
    std::string text;                   // 文字、错误值、名称、函数名(大写,去掉 _xlfn. 前缀)、运算符
    std::string sheet;                  // Name:前面写的工作表名
    std::vector<std::string> columns;   // Table:方括号里的各项,原样
    bool grouped = false;               // 外面有括号
    std::size_t begin = 0;              // Table:在公式里的位置(连同表名)
    std::size_t end = 0;
    FormulaRef ref;
    std::vector<FormulaNode> children;
};

struct Formula {
    FormulaNode root;
    std::vector<FormulaRef> refs;       // 按出现先后
};

// text 不带开头的等号。解析不了返回 nullopt,error 写原因。
std::optional<Formula> parse_formula(const std::string& text, std::string* error = nullptr);

// 引用搬到往下 rows 行、往右 columns 列之后的范围:相对的跟着走,$ 固定的不动;移出表外返回 nullopt。
std::optional<CellRange> moved_range(const FormulaRef& ref, int rows, int columns);
// 整条公式搬过去的写法,移出表外的引用变成 #REF!。解析不了返回 nullopt。
std::optional<std::string> moved_formula(const std::string& text, int rows, int columns);

// 文件写法与界面写法不同的地方:新函数带前缀(XLOOKUP → _xlfn.XLOOKUP),表格的本行写成
// 表名[[#This Row],[列]]。table 是公式所在的表格名,不在表格里是空串。text 要能解析。
std::string stored_formula(const std::string& text, const std::string& table);
std::string shown_formula(const std::string& text);

// 参数个数不对时返回说明;Excel 对这种公式同样报文件损坏。不认识的函数不管。
std::string argument_problem(const FormulaNode& node);

} // namespace acecode::documents
