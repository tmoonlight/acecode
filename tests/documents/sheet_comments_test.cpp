// 覆盖 Excel 文件自带批注的读写(src/adapters/documents/sheet_comments.cpp)。
// 样例 features.xlsx 的「销售」表由 Excel 自己写:C3 是旧式备注,B4 是带一条回复的新式批注。
#include "test_support/documents_fixture.hpp"
#include "documents/sheet_comments.hpp"
#include "documents/sheet_edit.hpp"

using namespace acecode_test::documents;

namespace {

std::string xlsx() { return fixture("features.xlsx"); }

std::vector<DocumentComment> comments_of(const std::string& bytes) {
    const auto package = Package::open(bytes);
    const auto workbook = package ? Workbook::load(*package, nullptr) : nullptr;
    EXPECT_TRUE(workbook);
    return workbook ? sheet_comments(*package, *workbook) : std::vector<DocumentComment>{};
}

const DocumentComment* at(const std::vector<DocumentComment>& comments, const std::string& place) {
    for (const auto& comment : comments) if (comment.place == place) return &comment;
    return nullptr;
}

json action(const char* name, const std::string& sheet, const std::string& cell, const std::string& text = "") {
    json out{{"action", name}, {"sheet", sheet}, {"cell", cell}};
    if (!text.empty()) out["text"] = text;
    return out;
}

int count_of(const std::string& text, const std::string& wanted) {
    int out = 0;
    for (auto found = text.find(wanted); found != std::string::npos; found = text.find(wanted, found + 1)) ++out;
    return out;
}

} // namespace

// 场景:读 Excel 自己写的两种批注。期望:新式的带回复,旧式的标明是备注;新式批注的备份不重复列出来。
TEST(DocumentsSheetComments, ReadsWhatExcelWrote) {
    const auto comments = comments_of(xlsx());
    ASSERT_EQ(comments.size(), 2u);
    EXPECT_EQ(comments[0].place, "销售!C3");
    EXPECT_TRUE(comments[0].note);
    EXPECT_EQ(comments[0].messages.front().text, "旧式备注:单价待确认");
    EXPECT_EQ(comments[0].messages.front().author, "王编辑");
    EXPECT_EQ(comments[1].place, "销售!B4");
    EXPECT_FALSE(comments[1].note);
    ASSERT_EQ(comments[1].messages.size(), 2u);
    EXPECT_EQ(comments[1].messages[0].text, "数量对吗?");
    EXPECT_EQ(comments[1].messages[0].author, "王编辑");
    EXPECT_EQ(comments[1].messages[0].date, "2026-12-22T09:58:26Z");
    EXPECT_EQ(comments[1].messages[1].text, "对的");
}

// 场景:只看一片区域、或者看另一张表。期望:只列这一片里的批注;别的表有批注时说一声,免得模型以为没有了。
TEST(DocumentsSheetComments, DescribesTheRangeAndNamesOtherSheets) {
    const auto package = Package::open(xlsx());
    const auto workbook = Workbook::load(*package, nullptr);
    const auto all = describe_sheet_comments(*package, *workbook, 0, std::nullopt, 1 << 20);
    EXPECT_NE(all.find("Note 销售!C3, by 王编辑:\n> 旧式备注:单价待确认\n"), std::string::npos) << all;
    EXPECT_NE(all.find("Comment 销售!B4, by 王编辑, 2026-12-22 09:58 UTC:\n> 数量对吗?\n  Reply by 王编辑"), std::string::npos) << all;
    EXPECT_EQ(describe_sheet_comments(*package, *workbook, 0, parse_range("B4"), 1 << 20).find("Note"), std::string::npos);
    EXPECT_EQ(describe_sheet_comments(*package, *workbook, 1, std::nullopt, 1 << 20), "\nOther sheets with comments: 销售 (2)\n");
}

// 场景:在已有批注的表里再加一条,回复并解决原来那条。
// 期望:都读得回来,署名 ACECode;旧式备份跟着更新;单元格内容不变,只动批注用到的部件。
TEST(DocumentsSheetComments, AddsRepliesAndResolves) {
    const auto edited = edit_sheet(xlsx(), {action("add_comment", "销售", "A2", "名称\n要统一"), action("reply_comment", "销售", "B4", "已核对"),
                                            action("resolve_comment", "销售", "B4")});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto comments = comments_of(edited.bytes);
    ASSERT_EQ(comments.size(), 3u);
    ASSERT_TRUE(at(comments, "销售!A2"));
    EXPECT_EQ(at(comments, "销售!A2")->messages.front().text, "名称\n要统一");
    EXPECT_EQ(at(comments, "销售!A2")->messages.front().author, "ACECode");
    ASSERT_EQ(at(comments, "销售!B4")->messages.size(), 3u);
    EXPECT_EQ(at(comments, "销售!B4")->messages[2].text, "已核对");
    EXPECT_TRUE(at(comments, "销售!B4")->resolved);
    EXPECT_NE(part_of(edited.bytes, "xl/comments1.xml").find("Reply:\n    已核对"), std::string::npos);
    EXPECT_EQ(changed_parts(xlsx(), edited.bytes), (std::set<std::string>{"xl/comments1.xml", "xl/drawings/vmlDrawing1.vml", "xl/persons/person.xml",
                                                                          "xl/threadedComments/threadedComment1.xml"}));
    const auto reopened = edit_sheet(edited.bytes, {action("resolve_comment", "销售", "B4").patch(json::array({{{"op", "add"}, {"path", "/resolved"}, {"value", false}}}))});
    EXPECT_FALSE(at(comments_of(reopened.bytes), "销售!B4")->resolved);
}

// 场景:从来没有过批注的工作簿,在两张表上各加一条,同一批里还改了单元格;一张表后面跟着表格部件那类必须排在后面的元素。
// 期望:缺的部件全部补齐,绘图引用插在规定的位置,单元格的改动也在。
TEST(DocumentsSheetComments, CreatesMissingParts) {
    const auto source = simple_workbook({{"一", "<row r=\"1\"><c r=\"A1\"><v>1</v></c></row>", "<pageMargins left=\"0.7\" right=\"0.7\" top=\"0.7\" bottom=\"0.7\" header=\"0.3\" footer=\"0.3\"/><extLst/>"},
                                         {"二", "", ""}});
    const auto edited = edit_sheet(source, {action("add_comment", "一", "A1", "第一张"), {{"action", "set_cells"}, {"sheet", "一"}, {"cell", "B1"}, {"values", {{"新写的"}}}},
                                            action("add_comment", "二", "XFD1048576", "最后一格")});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto comments = comments_of(edited.bytes);
    ASSERT_EQ(comments.size(), 2u);
    EXPECT_EQ(comments[1].place, "二!XFD1048576");
    EXPECT_EQ(cell(edited.bytes, "一", "B1"), "新写的");
    const auto sheet = part_of(edited.bytes, "xl/worksheets/sheet1.xml");
    EXPECT_NE(sheet.find("/><legacyDrawing r:id=\"rId"), std::string::npos) << sheet;
    EXPECT_NE(sheet.find("\"/><extLst/>"), std::string::npos) << sheet;
    EXPECT_NE(part_of(edited.bytes, "[Content_Types].xml").find("vmlDrawing"), std::string::npos);
}

// 场景:旧式备注。期望:能改内容(作者和字体留着)、能删;回复和解决都拒绝并说明;有备注的格子不能再加批注。
TEST(DocumentsSheetComments, ChangesOldNotes) {
    const auto edited = edit_sheet(xlsx(), {action("set_note", "销售", "C3", "单价已确认\n第二行")});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto comments = comments_of(edited.bytes);
    EXPECT_EQ(at(comments, "销售!C3")->messages.front().text, "单价已确认\n第二行");
    EXPECT_EQ(at(comments, "销售!C3")->messages.front().author, "王编辑");
    EXPECT_NE(part_of(edited.bytes, "xl/comments1.xml").find("<b/>"), std::string::npos);
    EXPECT_NE(edit_sheet(xlsx(), {action("reply_comment", "销售", "C3", "?")}).result.error.find("old-style note"), std::string::npos);
    EXPECT_NE(edit_sheet(xlsx(), {action("resolve_comment", "销售", "C3")}).result.error.find("old-style note"), std::string::npos);
    EXPECT_FALSE(edit_sheet(xlsx(), {action("add_comment", "销售", "C3", "?")}).result.ok);
    EXPECT_FALSE(edit_sheet(xlsx(), {action("add_comment", "销售", "B4", "?")}).result.ok);
    EXPECT_FALSE(edit_sheet(xlsx(), {action("set_note", "销售", "B4", "?")}).result.ok);
    EXPECT_FALSE(edit_sheet(xlsx(), {action("delete_comment", "销售", "D9")}).result.ok);
}

// 场景:删掉带回复的批注和旧式备注。期望:内容、备份、备注框一起去掉,别的格子不受影响;删光之后还能再加。
TEST(DocumentsSheetComments, DeletesEveryTrace) {
    const auto edited = edit_sheet(xlsx(), {action("delete_comment", "销售", "B4")});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    ASSERT_EQ(comments_of(edited.bytes).size(), 1u);
    EXPECT_EQ(count_of(part_of(edited.bytes, "xl/threadedComments/threadedComment1.xml"), "<threadedComment "), 0);
    EXPECT_EQ(count_of(part_of(edited.bytes, "xl/comments1.xml"), "<comment "), 1);
    EXPECT_EQ(count_of(part_of(edited.bytes, "xl/drawings/vmlDrawing1.vml"), "<v:shape "), 1);
    const auto none = edit_sheet(edited.bytes, {action("delete_comment", "销售", "C3")});
    EXPECT_TRUE(comments_of(none.bytes).empty());
    const auto again = edit_sheet(none.bytes, {action("add_comment", "销售", "C3", "重新加")});
    EXPECT_EQ(comments_of(again.bytes).size(), 1u);
}

// 场景:选中合并单元格里靠后的一格加批注;工作表受保护。
// 期望:批注挂在左上角那格(Excel 只认那格);受保护并锁了对象的表拒绝。
TEST(DocumentsSheetComments, FollowsMergedCellsAndProtection) {
    const std::string row = "<row r=\"1\"><c r=\"A1\"><v>1</v></c></row>";
    const auto merged = simple_workbook({{"表", row, "<mergeCells count=\"1\"><mergeCell ref=\"A1:C2\"/></mergeCells>"}});
    EXPECT_TRUE(at(comments_of(edit_sheet(merged, {action("add_comment", "表", "B2", "合并")}).bytes), "表!A1"));
    const auto locked = simple_workbook({{"表", row, "<sheetProtection sheet=\"1\" objects=\"1\" scenarios=\"1\"/>"}});
    EXPECT_NE(edit_sheet(locked, {action("add_comment", "表", "A1", "?")}).result.error.find("protected"), std::string::npos);
    const auto open = simple_workbook({{"表", row, "<sheetProtection sheet=\"1\"/>"}});
    EXPECT_TRUE(edit_sheet(open, {action("add_comment", "表", "A1", "可以")}).result.ok);
}
