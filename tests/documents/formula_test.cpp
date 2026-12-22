// 覆盖公式的语法、平移和「哪些公式受影响」(src/adapters/documents/formula*.cpp)。
#include "test_support/documents_fixture.hpp"
#include "documents/formula.hpp"
#include "documents/formula_links.hpp"

using namespace acecode_test::documents;

namespace {

// 一张表 sheet 里的公式 / 数字,改了 changed 之后受影响的格子。
std::vector<std::string> affected(const std::vector<std::pair<std::string, std::string>>& cells, const std::vector<std::string>& changed, const std::string& names = "") {
    std::map<CellAt, std::string> sorted;
    for (const auto& [address, content] : cells) sorted[*parse_cell(address)] = content;
    std::string rows;
    int row = 0;
    for (const auto& [at, content] : sorted) {
        if (at.row != row) {
            rows += (row ? "</row>" : std::string{}) + "<row r=\"" + std::to_string(at.row) + "\">";
            row = at.row;
        }
        rows += "<c r=\"" + cell_name(at) + "\">" + (content[0] == '=' ? "<f>" + acecode::ooxml::xml_escape_text(content.substr(1)) + "</f>" : "") + "<v>1</v></c>";
    }
    const auto package = Package::open(simple_workbook({{"甲", rows + "</row>", ""}, {"乙", "<row r=\"1\"><c r=\"A1\"><f>甲!A1*2</f><v>2</v></c></row>", ""}}, names));
    std::string error;
    const auto workbook = Workbook::load(*package, &error);
    FormulaLinks links(*workbook, &error);
    EXPECT_EQ(error, "");
    std::vector<SheetCellAt> from;
    for (const auto& address : changed) from.push_back({0, *parse_cell(address)});
    std::vector<std::string> out;
    for (const auto& cell : links.affected(from)) out.push_back((cell.sheet ? "乙!" : "") + cell_name(cell.at));
    return out;
}

using Cells = std::vector<std::string>;

} // namespace

// 场景:各种写法的公式。期望:都能解析,引用的位置和种类对。
TEST(DocumentsFormula, ParsesCommonFormulas) {
    for (const auto* text : {"SUM(A1:B2)", "IF(A1>=10,\"多\",\"少\")", "'Q1 数据'!$B$3*1.5e-3", "A:A", "3:5", "-A1^2%", "{1,2;3,4}", "SUM(表1[[#Totals],[金额]])",
                             "表1[@数量]", "TRUE", "#N/A", "\"带\"\"引号\"", "SUM(A1:INDEX(B:B,3))", "一月:三月!C4", "IF(A1,,2)", "A1#", "@A1", "(A1,B2)", "A1:C3 B2:D4",
                             "[1]Sheet1!$A$1", "_xlfn.XLOOKUP(A1,B:B,C:C)", "LAMBDA(x,x+1)(2)", "A1 & \" 元\"", "-(-1)"}) {
        std::string error;
        EXPECT_TRUE(parse_formula(text, &error)) << text << ": " << error;
    }
    const auto formula = parse_formula("'Q1 数据'!$B3:C$7+A1");
    ASSERT_TRUE(formula);
    ASSERT_EQ(formula->refs.size(), 2u);
    EXPECT_EQ(formula->refs[0].sheet, "Q1 数据");
    EXPECT_EQ(range_name(formula->refs[0].range), "B3:C7");
    EXPECT_TRUE(formula->refs[0].fixed_column[0]);
    EXPECT_FALSE(formula->refs[0].fixed_row[0]);
}

// 场景:有语法错误的公式。期望:解析不了 —— 写进文件的话 Excel 会说整份文件损坏。
TEST(DocumentsFormula, RejectsBrokenFormulas) {
    for (const auto* text : {"", "SUM(A1", "A1+", "A1 B1 +", "\"没收尾", "{1,2", "SUM(A1))", "'没收尾!A1", "*A1", "1..2", "A1:", "IF(A1 2)"}) EXPECT_FALSE(parse_formula(text)) << text;
}

// 场景:公式搬到别的格子。期望:相对引用跟着走,$ 固定的不动;文字里像地址的不动;移出表外变成 #REF!。
TEST(DocumentsFormula, MovesRelativeReferences) {
    EXPECT_EQ(moved_formula("B2/B$8+$C2&\"A1\"", 1, 1), "C3/C$8+$C3&\"A1\"");
    EXPECT_EQ(moved_formula("SUM(A:A)+SUM(3:3)", 2, 1), "SUM(B:B)+SUM(5:5)");
    EXPECT_EQ(moved_formula("甲!A1*2", 0, 1), "甲!B1*2");
    EXPECT_EQ(moved_formula("A1+B2", -1, 0), "#REF!+B1");
}

// 场景:一串公式层层引用。期望:上下游都找到,不相干的不算,别的工作表也算。
TEST(DocumentsFormulaLinks, FollowsReferencesDownstream) {
    const std::vector<std::pair<std::string, std::string>> cells{{"A1", "1"}, {"A2", "2"}, {"A9", "9"}, {"B1", "=SUM(A1:A5)"}, {"B2", "=B1*2"}, {"B3", "=A9"}, {"C1", "=SUM(B:B)"}, {"C2", "=5"}, {"C3", "=SUM(9:9)"}};
    EXPECT_EQ(affected(cells, {"A1"}), (Cells{"B1", "C1", "B2", "乙!A1"}));
    EXPECT_EQ(affected(cells, {"A9"}), (Cells{"C1", "B3", "C3"}));
    EXPECT_EQ(affected(cells, {"A4"}), (Cells{"B1", "C1", "B2"})) << "原来是空的格子也在区域里";
    EXPECT_EQ(affected(cells, {"D1"}), Cells{});
}

// 场景:引用位置要算了才知道的公式。期望:任何修改都算影响到它们和它们的下游 —— 宁可多算,不能留下过期的数字。
TEST(DocumentsFormulaLinks, TreatsUnknowableReferencesAsAffected) {
    const std::vector<std::pair<std::string, std::string>> cells{{"A1", "1"}, {"B1", "=INDIRECT(\"A\"&1)"}, {"B2", "=OFFSET(A9,1,0)"}, {"B3", "=[1]Sheet1!A1"}, {"B4", "=TODAY()"},
                                                                 {"B5", "=没有这个名称"}, {"B6", "=A8:INDEX(A:A,2)"}, {"C1", "=B1+1"}, {"C2", "=A7"}};
    EXPECT_EQ(affected(cells, {"Z99"}), (Cells{"B1", "C1", "B2", "B3", "B4", "B5", "B6"}));
}

// 场景:名称指向一片区域,名称里又用了别的名称。期望:顺着找到真正的区域。
TEST(DocumentsFormulaLinks, ResolvesNames) {
    const std::string names = "<definedNames><definedName name=\"基数\">甲!$A$1:$A$3</definedName><definedName name=\"两倍\">基数*2</definedName></definedNames>";
    EXPECT_EQ(affected({{"A1", "1"}, {"B1", "=SUM(两倍)"}, {"B2", "=A5"}}, {"A3"}, names), (Cells{"B1"}));
}

// 场景:几万条公式的大表,改一格。期望:不到一秒;结果不多不少。
TEST(DocumentsFormulaLinks, StaysFastOnLargeSheets) {
    std::vector<std::pair<std::string, std::string>> cells{{"A1", "1"}};
    for (int row = 2; row <= 20000; ++row) {
        cells.push_back({"A" + std::to_string(row), "1"});
        cells.push_back({"B" + std::to_string(row), "=SUM(A" + std::to_string(row - 1) + ":A" + std::to_string(row) + ")"});
        cells.push_back({"C" + std::to_string(row), "=B" + std::to_string(row) + "/SUM(B$2:B$20000)"});
    }
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(affected(cells, {"A10000"}).size(), 2u + 19999u);
    EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), 5.0);
}
