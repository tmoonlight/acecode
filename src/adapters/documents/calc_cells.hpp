#pragma once

// 计算公式时用的单元格:文件里的内容加上还没写回的修改,按列放,用到哪一列读哪一列。

#include "formula_links.hpp"
#include "sheet_write.hpp"

#include <deque>
#include <map>
#include <memory>
#include <vector>

namespace acecode::documents::calc {

struct PendingFormula {
    enum class State { New, Open, Done, Failed };
    SheetCellAt at;
    std::shared_ptr<const Formula> formula;  // 解析不了是空
    int rows = 0;                            // 共享公式:离写着原文的那一格多远
    int columns = 0;
    State state = State::New;
    bool circular = false;
    CellValue result;
};

struct CalcCell {
    int row = 0;
    int pending = -1;                        // 要算的公式的编号;-1 是现成的值
    CellValue value;
};

struct CalcColumn {
    bool loaded = false;
    bool has_pending = false;
    std::vector<CalcCell> cells;             // 有内容的,从上到下
    const CalcCell* find(int row) const;
};

class CalcCells {
public:
    // 要算的是 stale、改成公式的,以及文件里没有结果的公式。
    CalcCells(const Workbook& workbook, const std::map<int, CellChanges>& changes, const std::vector<SheetCellAt>& stale);

    const CalcColumn& column(int sheet, int column);
    int last_column(int sheet);
    // 这片里有没有算不了的数组公式结果。
    bool blocked(const SheetRange& area);
    PendingFormula& pending(int id) { return pending_[static_cast<std::size_t>(id)]; }

private:
    struct SheetData {
        bool ready = false;
        bool readable = false;
        bool other_rules = false;            // 打开了 Lotus 1-2-3 的计算规则
        std::vector<CalcColumn> columns;     // 下标是列号
        std::vector<std::vector<std::uint32_t>> cells;
        std::vector<CellRange> blocked;
    };
    SheetData& sheet(int index);
    void load(int index, int number, CalcColumn& out);
    bool stale(const SheetCellAt& at) const;
    void add(CalcColumn& out, CellAt at, int index, std::shared_ptr<const Formula> formula, int rows, int columns);
    void add_changed(CalcColumn& out, CellAt at, int index, const CellChange& change);
    std::shared_ptr<const Formula> parsed(const std::string& text) const;

    const Workbook& workbook_;
    const std::map<int, CellChanges>& changes_;
    const std::vector<SheetCellAt>& stale_;
    std::map<int, SheetData> sheets_;
    std::map<const SheetCell*, std::shared_ptr<const Formula>> shared_;
    std::deque<PendingFormula> pending_;     // 边算边添,已有的不能挪动
};

} // namespace acecode::documents::calc
