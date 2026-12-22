// 覆盖存盘前的检查(src/adapters/documents/document_check.cpp):故意弄坏的包一律不许存。
#include "test_support/documents_fixture.hpp"

using namespace acecode_test::documents;

namespace {

std::string problem(const std::string& broken, const std::string& baseline) {
    const auto checked = check_for_save(broken, baseline);
    EXPECT_TRUE(checked.bytes.empty());
    return checked.problems.empty() ? checked.error : checked.problems.front();
}

} // namespace

// 场景:没有改动、原文件本来就带着的问题。期望:照样能存,只拒绝新增的问题。
TEST(DocumentsCheck, AcceptsWhatWasAlreadyThere) {
    const auto word = fixture("features.docx");
    EXPECT_EQ(check_for_save(word, word).bytes, word);
    const auto odd = with_part_change(word, "word/document.xml", "<w:commentReference w:id=\"5\"/>", "<w:commentReference w:id=\"55\"/>");
    const auto edited = with_part_change(odd, "word/document.xml", "第二节的正文", "第二节的文字");
    EXPECT_FALSE(check_for_save(edited, odd).bytes.empty());
}

// 场景:XML 断了、少了部件、关系编号对不上、批注不存在、单元格不以段落结尾、内容类型缺失。
// 期望:每一种都查得出来并说明是哪里 —— 这些 Word 会报「无法打开文件」。
TEST(DocumentsCheck, RejectsBrokenWordFiles) {
    const auto word = fixture("features.docx");
    const auto broken = [&word](const char* find, const char* replacement) { return problem(with_part_change(word, "word/document.xml", find, replacement), word); };
    EXPECT_FALSE(broken("</w:body>", "").empty());
    EXPECT_EQ(problem(with_part_change(word, "word/styles.xml", "</w:styles>", ""), word), "unreadable XML: word/styles.xml");
    EXPECT_NE(broken("<w:commentReference w:id=\"5\"/>", "<w:commentReference w:id=\"55\"/>").find("comment is missing"), std::string::npos);
    EXPECT_NE(broken("r:id=\"rId11\"", "r:id=\"rId99\"").find("unknown relationship"), std::string::npos);
    EXPECT_NE(broken("<w:p w14:paraId=\"4CE4A7B1\" w14:textId=\"77777777\" w:rsidR=\"00E774DC\" w:rsidRDefault=\"00E774DC\" w:rsidP=\"00E774DC\"/>", "").find("does not end with a paragraph"), std::string::npos);
    const auto package = Package::open(word);
    package->remove("word/footnotes.xml");
    EXPECT_NE(problem(*package->save(), word).find("word/footnotes.xml"), std::string::npos);
    const auto extra = Package::open(word);
    extra->write("word/media/a.unknown", "x");
    EXPECT_EQ(problem(*extra->save(), word), "part has no content type: word/media/a.unknown");
}

// 场景:样式编号越界、表格标题与单元格不一致、共享公式没有首格、单元格乱序。期望:都拒绝。
TEST(DocumentsCheck, RejectsBrokenWorkbooks) {
    const auto sheet = fixture("features.xlsx");
    const auto broken = [&sheet](const char* part, const char* find, const char* replacement) { return problem(with_part_change(sheet, part, find, replacement), sheet); };
    constexpr const char* kSales = "xl/worksheets/sheet1.xml";
    EXPECT_NE(broken(kSales, "<c r=\"E2\" s=\"1\">", "<c r=\"E2\" s=\"999\">").find("unknown cell format"), std::string::npos);
    EXPECT_NE(broken("xl/tables/table1.xml", "name=\"数量\"", "name=\"件数\"").find("table heading does not match"), std::string::npos);
    EXPECT_NE(broken(kSales, "<f t=\"shared\" ref=\"B9:B12\" si=\"0\">B2/B$8</f>", "").find("shared formula without its first cell"), std::string::npos);
    EXPECT_NE(broken(kSales, "<c r=\"B2\">", "<c r=\"A1\">").find("unreadable worksheet"), std::string::npos);
}

// 场景:不是 Office 文件、加密文件。期望:给出原因,不当成能存。
TEST(DocumentsCheck, RejectsOtherFiles) {
    EXPECT_FALSE(check_for_save("not a zip", "").error.empty());
    EXPECT_FALSE(check_for_save(fixture("../slides/features.pptx"), "").error.empty());
}
