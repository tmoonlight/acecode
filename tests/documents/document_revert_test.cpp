// 覆盖撤销和重做(src/adapters/documents/document_revert.cpp):之后没人动过就整份换回;
// 又被 AI 或 Office 改过别处时只退回自己改的几处;同一处又变过就拒绝。
#include "test_support/documents_fixture.hpp"

using namespace acecode_test::documents;

namespace {

// 撤销一次修改,并过一遍存盘前检查;结果交给真 Word / Excel 核对。
std::string undo(DocumentKind kind, const std::string& before, const std::string& after, const std::string& current) {
    std::string error;
    auto out = revert_document_edits(kind, before, after, current, error);
    EXPECT_TRUE(out) << error;
    if (!out) return {};
    auto checked = check_for_save(std::move(*out), current);
    EXPECT_TRUE(checked.problems.empty()) << checked.problems.front();
    keep_output(kind, checked.bytes);
    return checked.bytes;
}

std::string refusal(DocumentKind kind, const std::string& before, const std::string& after, const std::string& current) {
    std::string error;
    EXPECT_FALSE(revert_document_edits(kind, before, after, current, error));
    return error;
}

std::string word(const std::string& source, const json& edits) {
    const auto edited = edit_word(source, edits);
    EXPECT_TRUE(edited.result.ok) << edited.result.error;
    return edited.bytes;
}
std::string sheet(const std::string& source, const json& edits) {
    const auto edited = edit_sheet(source, edits);
    EXPECT_TRUE(edited.result.ok) << edited.result.error;
    return edited.bytes;
}
json set_text(int paragraph, const std::string& text) { return {{"action", "set_text"}, {"paragraph", paragraph}, {"text", text}}; }
json set_cell(const std::string& cell, const json& value) { return {{"action", "set_cells"}, {"sheet", "销售"}, {"cell", cell}, {"values", value}}; }

const char* const kChanged = "what this edit changed has been changed again since";

} // namespace

// 场景:撤销时文件还是自己改完的样子。期望:逐字节回到修改之前。
TEST(DocumentsRevert, RestoresTheWholeFileWhenNobodyElseChangedIt) {
    const auto source = fixture("features.docx");
    const auto edited = word(source, set_text(27, "改过"));
    EXPECT_EQ(undo(DocumentKind::Word, source, edited, edited), source);
}

// 场景:用户改了第 4 段,接着 AI 改了紧挨着的第 5 段,还在后面插了一段;或者用户改的在后面,AI 在前面插了一段。然后用户撤销。
// 期望:只有用户那段回到原来的文字,AI 的修改都在;再重做也只动这一段。
// 回归:整份写回修改之前的内容会把 AI 后来的修改一起丢掉。
TEST(DocumentsRevert, KeepsWhatWasChangedElsewhereInWord) {
    const auto source = fixture("features.docx");
    const auto text = [](const std::string& bytes, std::size_t number) {
        const auto line = word_text(bytes, number, number);
        return line.substr(line.find(": ") + 2);
    };
    const json theirs{{{"action", "replace_text"}, {"paragraph", 5}, {"find", "1200"}, {"replace", "1300"}}, {{"action", "insert_paragraphs"}, {"after", 7}, {"text", "AI 插的一段"}}};
    for (const std::size_t number : {4, 27}) {
        SCOPED_TRACE(number);
        const std::size_t moved = number > 7 ? number + 1 : number;
        const auto mine = word(source, set_text(static_cast<int>(number), "我改的"));
        const auto undone = undo(DocumentKind::Word, source, mine, word(mine, theirs));
        EXPECT_EQ(text(undone, moved), text(source, number));
        EXPECT_NE(text(undone, 5).find("1300"), std::string::npos);
        EXPECT_NE(text(undone, 8).find("AI 插的一段"), std::string::npos);
        const auto redone = undo(DocumentKind::Word, mine, source, undone);
        EXPECT_NE(text(redone, moved).find("我改的"), std::string::npos);
        EXPECT_NE(text(redone, 5).find("1300"), std::string::npos);
    }
}

// 场景:用户改的那一段后来又被 AI 改了。期望:不撤销并说明,不会拿旧内容盖掉 AI 的修改。
TEST(DocumentsRevert, RefusesWhenTheSamePlaceChangedAgain) {
    const auto source = fixture("features.docx");
    const auto mine = word(source, set_text(27, "我改的"));
    EXPECT_EQ(refusal(DocumentKind::Word, source, mine, word(mine, set_text(27, "AI 又改了"))), kChanged);
    const auto book = fixture("features.xlsx");
    const auto filled = sheet(book, set_cell("B3", 1));
    EXPECT_EQ(refusal(DocumentKind::Sheet, book, filled, sheet(filled, set_cell("B3", 2))), kChanged);
}

// 场景:用户删掉一条带回复的批注,AI 又在别处加了一条,然后用户撤销删除。
// 期望:批注连同回复回到原来的位置,AI 加的那条还在。
TEST(DocumentsRevert, BringsBackWordComments) {
    const auto source = fixture("features.docx");
    const auto comments = [](const std::string& bytes) { return contents(DocumentKind::Word, bytes).at("comments"); };
    const auto mine = word(source, {{"action", "delete_comment"}, {"comment", 1}});
    const auto theirs = word(mine, {{"action", "add_comment"}, {"paragraph", 27}, {"text", "AI 的批注"}});
    const auto undone = undo(DocumentKind::Word, source, mine, theirs);
    const auto now = comments(undone);
    EXPECT_EQ(now.size(), comments(source).size() + 1);
    EXPECT_EQ(now.at(0), comments(source).at(0));
    // 别人已经在这条下面回复过,撤销新建会连回复一起弄丢:不撤销。
    const auto added = word(source, {{"action", "add_comment"}, {"paragraph", 27}, {"text", "我的批注"}});
    const auto id = comments(added).back().at("id");
    EXPECT_EQ(refusal(DocumentKind::Word, source, added, word(added, {{"action", "reply_comment"}, {"comment", id}, {"text", "回复"}})), kChanged);
}

// 场景:用户改了一个数字(有公式依赖它)并把一格标成黄色,AI 又改了别的格子和格式,然后用户撤销。
// 期望:自己改的两格回到原来的值和格式,AI 改的还在;依赖它们的公式不留旧结果。
// 回归:公式的旧结果是按修改之前的数字算的,AI 改过别的数字之后再放回去就是错的。
TEST(DocumentsRevert, KeepsWhatWasChangedElsewhereInExcel) {
    const auto source = fixture("features.xlsx");
    const auto mine = sheet(source, {set_cell("B2", 999), {{"action", "format"}, {"sheet", "销售"}, {"range", "A3"}, {"fill", "#FFFF00"}}});
    const auto theirs = sheet(mine, {set_cell("B3", 5), {{"action", "format"}, {"sheet", "销售"}, {"range", "A4"}, {"bold", true}}, set_cell("K20", "AI 写的")});
    const auto undone = undo(DocumentKind::Sheet, source, mine, theirs);
    EXPECT_EQ(cell(undone, "销售", "B2"), cell(source, "销售", "B2"));
    EXPECT_EQ(cell(undone, "销售", "B3"), "5");
    EXPECT_EQ(cell(undone, "销售", "K20"), "AI 写的");
    const auto before = part_of(source, "xl/worksheets/sheet1.xml");
    const auto after = part_of(undone, "xl/worksheets/sheet1.xml");
    const auto a3 = before.substr(before.find("<c r=\"A3\""), 30);
    EXPECT_NE(after.find(a3), std::string::npos) << a3;
    std::size_t waiting = 0;
    const auto now = contents(DocumentKind::Sheet, undone);
    for (const auto& [at, item] : now.at("销售").items()) if (item[0] != "" && item[1] == "") ++waiting;
    EXPECT_GT(waiting, 0u);
}

// 场景:覆盖了一组共享公式的首格,AI 又改了别处,然后撤销。期望:整组公式都和原来一样。
TEST(DocumentsRevert, RestoresSharedFormulas) {
    const auto source = simple_workbook({{"销售",
        "<row r=\"1\"><c r=\"A1\"><v>1</v></c><c r=\"B1\"><f t=\"shared\" ref=\"B1:B3\" si=\"0\">A1*2</f><v>2</v></c></row>"
        "<row r=\"2\"><c r=\"A2\"><v>2</v></c><c r=\"B2\"><f t=\"shared\" si=\"0\"/><v>4</v></c></row>"
        "<row r=\"3\"><c r=\"A3\"><v>3</v></c><c r=\"B3\"><f t=\"shared\" si=\"0\"/><v>6</v></c></row>", ""}});
    const auto mine = sheet(source, set_cell("B1", 7));
    const auto undone = undo(DocumentKind::Sheet, source, mine, sheet(mine, set_cell("D1", "别处")));
    for (const auto* at : {"1", "2", "3"}) EXPECT_EQ(cell(undone, "销售", std::string("B") + at).substr(0, 5), std::string("=A") + at + "*2");
    // 只撤销首格以外的一格也一样。
    const auto second = sheet(source, set_cell("B2", 7));
    const auto back = undo(DocumentKind::Sheet, source, second, sheet(second, set_cell("D1", "别处")));
    EXPECT_EQ(cell(back, "销售", "B2").substr(0, 5), "=A2*2");
}

// 场景:改了表格的列名,AI 又改了别处,然后撤销。期望:标题格和表格登记的列名一起回来。
TEST(DocumentsRevert, RestoresTableColumns) {
    const auto source = fixture("features.xlsx");
    const auto package = Package::open(source);
    const auto workbook = Workbook::load(*package, nullptr);
    ASSERT_FALSE(workbook->tables().empty());
    const auto& table = workbook->tables().front();
    const auto& name = workbook->sheets()[static_cast<std::size_t>(table.sheet)].name;
    const auto header = [&](const std::string& text) { return json{{"action", "set_cells"}, {"sheet", name}, {"cell", cell_name(table.range.first)}, {"values", text}}; };
    const auto mine = sheet(source, header("新列名"));
    ASSERT_NE(part_of(mine, table.part), part_of(source, table.part));
    const auto undone = undo(DocumentKind::Sheet, source, mine, sheet(mine, {{"action", "add_comment"}, {"sheet", name}, {"cell", "A1"}, {"text", "别处"}}));
    EXPECT_EQ(part_of(undone, table.part), part_of(source, table.part));
}

// 场景:用户在一张从来没有批注的表里加了一条,AI 又在另一格加了一条,然后用户撤销;以及撤销删除。
// 期望:只去掉自己那条,AI 的那条照常能打开;删掉的连同回复回来。
TEST(DocumentsRevert, RevertsSheetComments) {
    const auto places = [](const std::string& bytes) {
        std::string out;
        const auto listed = contents(DocumentKind::Sheet, bytes);
        for (const auto& item : listed.at("")) out += item.at("place").get<std::string>() + " ";
        return out;
    };
    const auto comment = [](const char* at, const char* text) { return json{{"action", "add_comment"}, {"sheet", "表"}, {"cell", at}, {"text", text}}; };
    const auto plain = simple_workbook({{"表", "<row r=\"1\"><c r=\"A1\"><v>1</v></c></row>", ""}});
    const auto mine = sheet(plain, comment("A1", "我的"));
    EXPECT_EQ(places(undo(DocumentKind::Sheet, plain, mine, sheet(mine, comment("B2", "AI 的")))), "表!B2 ");

    const auto source = fixture("features.xlsx");
    const auto deleted = sheet(source, {{{"action", "delete_comment"}, {"sheet", "销售"}, {"cell", "B4"}}, {{"action", "delete_comment"}, {"sheet", "销售"}, {"cell", "C3"}}});
    const auto undone = undo(DocumentKind::Sheet, source, deleted, sheet(deleted, set_cell("K20", "AI 写的")));
    EXPECT_EQ(contents(DocumentKind::Sheet, undone).at(""), contents(DocumentKind::Sheet, source).at(""));
}
