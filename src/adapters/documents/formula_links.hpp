#pragma once

// 哪些公式会受一次修改影响(docs/documents.md)。宁可多算,不可漏掉:漏一个就会留下过期的数字。

#include "formula.hpp"
#include "workbook.hpp"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace acecode::documents {

struct SheetCellAt {
    int sheet = 0;
    CellAt at;
    bool operator==(const SheetCellAt& other) const { return sheet == other.sheet && at == other.at; }
    bool operator<(const SheetCellAt& other) const { return sheet != other.sheet ? sheet < other.sheet : at < other.at; }
};

struct SheetRange {
    int sheet = 0;
    CellRange range;
};

// 一条公式用到的地方。anywhere:引用位置要算了才知道(INDIRECT、OFFSET、外部工作簿、
// 不认识的名称……),或者每次都变(TODAY、RAND),任何修改都算影响它。
struct FormulaInputs {
    std::vector<SheetRange> ranges;
    bool anywhere = false;
};
FormulaInputs formula_inputs(const Workbook& workbook, const Formula& formula, SheetCellAt at, int rows = 0, int columns = 0);

// 公式里写的名称指的是哪一个:只在这张工作表里有效的优先。没有返回空指针。
const WorkbookName* find_name(const Workbook& workbook, const FormulaNode& node, int sheet);

class FormulaLinks {
public:
    // 读出全部公式。有工作表读不了时 error 写原因。
    FormulaLinks(const Workbook& workbook, std::string* error);

    std::size_t count() const { return formulas_.size(); }
    // 内容变了的格子会影响到的公式格,连同它们的下游;不含 changed 自己。
    std::vector<SheetCellAt> affected(const std::vector<SheetCellAt>& changed);

private:
    struct Item {
        SheetCellAt at;
        CellRange output;
        bool reached = false;
    };
    struct Watch {
        SheetRange area;
        std::vector<std::uint32_t> formulas;
    };
    void watch(const SheetRange& area, std::uint32_t formula);
    void reach(const SheetRange& area, std::vector<std::uint32_t>& queue);
    void collect(std::vector<std::uint32_t>& bucket, const SheetRange& area, std::vector<std::uint32_t>& queue);

    std::vector<Item> formulas_;
    std::vector<std::uint32_t> anywhere_;
    std::vector<Watch> watches_;
    std::unordered_map<std::string, std::uint32_t> known_;               // 同一片区域只记一次
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> bins_; // 工作表 + 列 + 行段 → watches_
};

} // namespace acecode::documents
