// 覆盖公式计算(src/adapters/documents/formula_eval.cpp、formula_rules.cpp、calc_cells.cpp)。
// 样例 formulas.xlsx 由 tests/scripts/office_formulas.py 用真 Excel 生成:Z 列是公式和 Excel 自己算的结果,
// AA 列写着「?」的是我们有意不算、留给 Excel 的。
#include "test_support/documents_fixture.hpp"
#include "documents/formula_eval.hpp"
#include "documents/sheet_edit.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>

using namespace acecode_test::documents;

namespace {

struct Outcome {
    SheetCellAt at;
    std::string formula;
    CellValue excel;                     // 文件里存着的结果
    std::optional<CellValue> ours;
};

// 把每条公式都当成要重算的,再与文件里存着的结果放在一起。
std::vector<Outcome> calculate_all(const Workbook& workbook) {
    std::vector<Outcome> out;
    std::vector<SheetCellAt> all;
    for (std::size_t i = 0; i < workbook.sheets().size(); ++i) {
        const auto* sheet = workbook.sheet(static_cast<int>(i));
        if (!sheet) continue;
        for (const auto& cell : sheet->cells()) {
            if (!cell.formula_end) continue;
            all.push_back({static_cast<int>(i), cell.at});
            out.push_back({all.back(), workbook.formula(*sheet, cell), workbook.value(*sheet, cell), std::nullopt});
        }
    }
    const std::map<int, CellChanges> none;
    FormulaCalculator calculator(workbook, none, all);
    for (auto& item : out) item.ours = calculator.result(item.at);
    return out;
}

// 数字比 15 位有效数字,与 Excel 显示的一样多。
bool same_result(const CellValue& a, const CellValue& b) {
    if (a.kind != b.kind) return false;
    if (a.kind != CellValue::Kind::Number) return a == b;
    return a.number == b.number || std::fabs(a.number - b.number) <= 1e-14 * std::fabs(b.number);
}
std::string sheet_cell(const char* at, const std::string& inside, const char* type = "") {
    return "<c r=\"" + std::string(at) + "\"" + (*type ? " t=\"" + std::string(type) + "\"" : "") + ">" + inside + "</c>";
}
std::string value(double number) { return "<v>" + exact_number(number) + "</v>"; }
std::string formula(const std::string& text, double result) { return "<f>" + text + "</f>" + value(result); }
json set(const char* sheet, const char* at, json values) { return {{"action", "set_cells"}, {"sheet", sheet}, {"cell", at}, {"values", std::move(values)}}; }

std::string written(const std::optional<CellValue>& value) {
    if (!value) return "(left to Excel)";
    return value->kind == CellValue::Kind::Number ? exact_number(value->number) : described_value(*value, false, "General");
}

} // namespace

// 场景:样例里每条公式都重新算一遍。期望:与 Excel 存下的结果逐条相同;标了「?」的必须说算不了,没标的必须算得出来。
// 回归表现:某条规则被改得与 Excel 不一致时,这里会写出公式和两边的结果。
TEST(DocumentsFormulaResults, MatchExcel) {
    const auto package = Package::open(fixture("formulas.xlsx"));
    std::string error;
    const auto workbook = Workbook::load(*package, &error);
    ASSERT_TRUE(workbook) << error;
    std::size_t computed = 0;
    for (const auto& item : calculate_all(*workbook)) {
        if (item.at.at.column != 26) continue;
        const auto& sheet = *workbook->sheet(item.at.sheet);
        const auto* mark = sheet.find({item.at.at.row, 27});
        const auto where = workbook->sheets()[static_cast<std::size_t>(item.at.sheet)].name + "!" + cell_name(item.at.at) + " =" + item.formula;
        EXPECT_EQ(!item.ours, mark && !mark->empty()) << where << ": " << written(item.ours) << ", Excel " << written(item.excel);
        if (!item.ours) continue;
        ++computed;
        EXPECT_TRUE(same_result(*item.ours, item.excel)) << where << ": " << written(item.ours) << ", Excel " << written(item.excel);
    }
    EXPECT_GT(computed, 300u) << "样例没有读全";
}

// 场景:样例之外的真实工作簿,由环境变量 ACE_DOCUMENTS_SAMPLES 指定目录,平时跳过。
// 期望:算出来的都与文件里存着的结果相同。
TEST(DocumentsFormulaResults, MatchStoredResultsInSampleWorkbooks) {
    const char* folder = std::getenv("ACE_DOCUMENTS_SAMPLES");
    if (!folder) GTEST_SKIP() << "set ACE_DOCUMENTS_SAMPLES to a folder of .xlsx files";
    std::map<std::string, int> left;
    std::size_t total = 0;
    std::size_t computed = 0;
    std::size_t different = 0;
    std::size_t rounding = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(folder)) {
        if (entry.path().extension() != ".xlsx" && entry.path().extension() != ".xlsm") continue;
        const auto package = open_workbook(read_bytes(entry.path()), nullptr);
        const auto workbook = package ? Workbook::load(*package, nullptr) : nullptr;
        if (!workbook) continue;
        for (const auto& item : calculate_all(*workbook)) {
            if (item.excel.kind == CellValue::Kind::Blank) continue;
            ++total;
            if (!item.ours) {
                ++left[item.formula.substr(0, item.formula.find('('))];
                continue;
            }
            ++computed;
            if (same_result(*item.ours, item.excel)) {
                rounding += !(*item.ours == item.excel);
                continue;
            }
            if (++different <= 60) {
                ADD_FAILURE() << entry.path().filename().u8string() << " " << workbook->sheets()[static_cast<std::size_t>(item.at.sheet)].name << "!"
                              << cell_name(item.at.at) << " =" << item.formula.substr(0, 200) << ": " << written(item.ours) << ", stored " << written(item.excel);
            }
        }
    }
    std::cout << total << " formulas, " << computed << " calculated, " << different << " different, " << rounding << " differ only after 14 digits\n";
    std::vector<std::pair<int, std::string>> common;
    for (const auto& [name, count] : left) common.push_back({count, name});
    std::sort(common.rbegin(), common.rend());
    for (std::size_t i = 0; i < common.size() && i < 25; ++i) std::cout << "  left to Excel: " << common[i].first << " x " << common[i].second.substr(0, 60) << "\n";
}

// 场景:改一个数,用到它的公式分在两张表里,一条接一条。期望:整条链都是新结果,报告里写明新值,没有待重算的。
TEST(DocumentsFormulaResults, FollowsAChainAcrossSheets) {
    const auto source = simple_workbook({
        {"数据", "<row r=\"1\">" + sheet_cell("A1", value(2)) + sheet_cell("B1", formula("A1*10", 20)) + "</row><row r=\"2\">" + sheet_cell("A2", value(3)) + sheet_cell("B2", formula("汇总!A1+1", 24)) + "</row>", ""},
        {"汇总", "<row r=\"1\">" + sheet_cell("A1", formula("SUM(数据!B1,数据!A2)", 23)) + sheet_cell("B1", "<f>IF(数据!B2&gt;50,\"多\",\"少\")</f><v>少</v>", "str") + "</row>", ""}});
    const auto edited = edit_sheet(source, {set("数据", "A1", 5)});
    EXPECT_EQ(cell(edited.bytes, "数据", "B1"), "=A1*10 → 50");
    EXPECT_EQ(cell(edited.bytes, "汇总", "A1"), "=SUM(数据!B1,数据!A2) → 53");
    EXPECT_EQ(cell(edited.bytes, "数据", "B2"), "=汇总!A1+1 → 54");
    EXPECT_EQ(cell(edited.bytes, "汇总", "B1"), "=IF(数据!B2>50,\"多\",\"少\") → 多");
    EXPECT_TRUE(edited.result.warnings.empty());
    EXPECT_NE(edited.result.after.find("4 formulas were recalculated: 数据!B1 = 50; 数据!B2 = 54; 汇总!A1 = 53; 汇总!B1 = 多"), std::string::npos) << edited.result.after;
}

// 场景:下游有循环引用、有不支持的函数,也有不受它们影响的。期望:循环里的、不支持的和用到它们的都去掉旧结果并说明;
// 别的照常算;没走到的分支不算「用到」。
TEST(DocumentsFormulaResults, LeavesWhatItCannotCalculateToExcel) {
    const auto source = simple_workbook({{"表", "<row r=\"1\">" + sheet_cell("A1", value(1)) + sheet_cell("B1", formula("A1+1", 2)) + sheet_cell("C1", formula("B1+D1", 9)) +
        sheet_cell("D1", formula("C1", 9)) + sheet_cell("E1", formula("SUMPRODUCT(A1:A1)", 1)) + sheet_cell("F1", formula("E1+1", 2)) + sheet_cell("G1", formula("IF(B1&gt;0,B1,E1)", 2)) +
        sheet_cell("H1", formula("D1*2", 18)) + "</row>", ""}});
    const auto edited = edit_sheet(source, {set("表", "A1", 5)});
    EXPECT_EQ(cell(edited.bytes, "表", "B1"), "=A1+1 → 6");
    EXPECT_EQ(cell(edited.bytes, "表", "G1"), "=IF(B1>0,B1,E1) → 6");
    for (const auto* at : {"C1", "D1", "E1", "F1", "H1"}) EXPECT_NE(cell(edited.bytes, "表", at).find("not calculated yet"), std::string::npos) << at;
    ASSERT_EQ(edited.result.warnings.size(), 1u);
    EXPECT_NE(edited.result.warnings.front().find("5 formulas depend"), std::string::npos) << edited.result.warnings.front();
}

// 场景:SUMIF 的求和区域只写了左上角 C1,实际加的是 C1:C3;改的是 C3。期望:结果跟着变。
// 回归:只按写出来的 C1 判断时,这条公式会留着旧数字。
TEST(DocumentsFormulaResults, SeesTheWholeAreaThatSumifAdds) {
    const auto source = simple_workbook({{"表",
        "<row r=\"1\">" + sheet_cell("A1", value(1)) + sheet_cell("C1", value(10)) + sheet_cell("E1", formula("SUMIF(A1:A3,1,C1)", 40)) + "</row>"
        "<row r=\"2\">" + sheet_cell("A2", value(2)) + sheet_cell("C2", value(20)) + "</row><row r=\"3\">" + sheet_cell("A3", value(1)) + sheet_cell("C3", value(30)) + "</row>", ""}});
    EXPECT_EQ(cell(edit_sheet(source, {set("表", "C3", 7)}).bytes, "表", "E1"), "=SUMIF(A1:A3,1,C1) → 17");
}

// 场景:数组公式铺在 B1:B3 上,C1 用到其中一格。先改它的来源,再另写一条用到它的公式。
// 期望:两次都说待重算。回归:B2 的旧结果去掉之后是空的,不能当成 0 来算。
TEST(DocumentsFormulaResults, DoesNotReadClearedArrayResultsAsEmpty) {
    const auto source = simple_workbook({{"表",
        "<row r=\"1\">" + sheet_cell("A1", value(1)) + sheet_cell("B1", "<f t=\"array\" ref=\"B1:B3\">A1:A3*2</f><v>2</v>") + sheet_cell("C1", formula("B2+1", 5)) + "</row>"
        "<row r=\"2\">" + sheet_cell("A2", value(2)) + sheet_cell("B2", value(4)) + "</row><row r=\"3\">" + sheet_cell("A3", value(3)) + sheet_cell("B3", value(6)) + "</row>", ""}});
    const auto first = edit_sheet(source, {set("表", "A1", 5)});
    EXPECT_NE(cell(first.bytes, "表", "C1").find("not calculated yet"), std::string::npos);
    const auto second = edit_sheet(first.bytes, {set("表", "D1", "=SUM(B1:B3)")});
    EXPECT_NE(cell(second.bytes, "表", "D1").find("not calculated yet"), std::string::npos) << cell(second.bytes, "表", "D1");
}

// 场景:六万行的累计,每行用到上一行,改第一个数。期望:都算得出来,不会因为链条太长而崩溃。
TEST(DocumentsFormulaResults, HandlesVeryLongChains) {
    std::string rows = "<row r=\"1\">" + sheet_cell("A1", value(1)) + sheet_cell("B1", formula("A1", 1)) + "</row>";
    for (int row = 2; row <= 60000; ++row) {
        const auto n = std::to_string(row);
        rows += "<row r=\"" + n + "\">" + sheet_cell(("A" + n).c_str(), value(1)) + sheet_cell(("B" + n).c_str(), formula("B" + std::to_string(row - 1) + "+A" + n, row)) + "</row>";
    }
    const auto edited = edit_sheet(simple_workbook({{"表", rows, ""}}), {set("表", "A1", 11)});
    EXPECT_EQ(cell(edited.bytes, "表", "B60000"), "=B59999+A60000 → 60010");
    EXPECT_TRUE(edited.result.warnings.empty());
}

// 场景:两万行都写成 SUM(A$1:A行),算完要加两亿次。期望:到了上限就停,剩下的说待重算;给出的结果都是对的。
TEST(DocumentsFormulaResults, StopsWhenThereIsTooMuchToCalculate) {
    std::string rows;
    for (int row = 1; row <= 20000; ++row) {
        const auto n = std::to_string(row);
        rows += "<row r=\"" + n + "\">" + sheet_cell(("A" + n).c_str(), value(1)) + sheet_cell(("B" + n).c_str(), formula("SUM(A$1:A" + n + ")", row)) + "</row>";
    }
    const auto edited = edit_sheet(simple_workbook({{"表", rows, ""}}), {set("表", "A1", 11)});
    ASSERT_EQ(edited.result.warnings.size(), 1u);
    EXPECT_EQ(cell(edited.bytes, "表", "B1000"), "=SUM(A$1:A1000) → 1010");
    EXPECT_NE(cell(edited.bytes, "表", "B20000").find("not calculated yet"), std::string::npos);
}

// 场景:改了数字但公式的结果没变。期望:那一格逐字节不动,也不报告。
TEST(DocumentsFormulaResults, LeavesUnchangedResultsAlone) {
    const auto kept = sheet_cell("B1", "<f>IF(A1&gt;0,\"是\",\"否\")</f><v>是</v>", "str");
    const auto source = simple_workbook({{"表", "<row r=\"1\">" + sheet_cell("A1", value(1)) + kept + "</row>", ""}});
    const auto edited = edit_sheet(source, {set("表", "A1", 5)});
    EXPECT_NE(part_of(edited.bytes, "xl/worksheets/sheet1.xml").find(kept), std::string::npos);
    EXPECT_TRUE(edited.result.warnings.empty());
    EXPECT_EQ(edited.result.after.find("recalculated"), std::string::npos) << edited.result.after;
}

// 场景:写入新公式,结果分别是文字、布尔、错误、数字。期望:结果跟公式一起写进文件,类型都对。
TEST(DocumentsFormulaResults, StoresTheResultOfNewFormulas) {
    const auto source = simple_workbook({{"表", "<row r=\"1\">" + sheet_cell("A1", value(3)) + "</row>", ""}});
    const auto edited = edit_sheet(source, {set("表", "B1", {{"=\"第\"&A1&\"名 <1>\"", "=A1>2", "=A1/0", "=D1", "=A1*1.5"}})});
    EXPECT_EQ(cell(edited.bytes, "表", "B1:F1"), "=\"第\"&A1&\"名 <1>\" → 第3名 <1> | C1: =A1>2 → TRUE | D1: =A1/0 → #DIV/0! | E1: =D1 → #DIV/0! | F1: =A1*1.5 → 4.5");
    EXPECT_TRUE(edited.result.warnings.empty());
}

// 场景:工作簿用 1904 日期,或者设成「以显示的精度计算」。期望:规则不同,一律留给 Excel。
TEST(DocumentsFormulaResults, LeavesOtherCalculationRulesToExcel) {
    const std::vector<SimpleSheet> sheets{{"表", "<row r=\"1\">" + sheet_cell("A1", value(1)) + sheet_cell("B1", formula("A1+1", 2)) + "</row>", ""}};
    for (const auto& source : {simple_workbook(sheets, "", "<workbookPr date1904=\"1\"/>"), simple_workbook(sheets, "<calcPr fullPrecision=\"0\"/>")}) {
        EXPECT_NE(cell(edit_sheet(source, {set("表", "A1", 5)}).bytes, "表", "B1").find("not calculated yet"), std::string::npos);
    }
}
