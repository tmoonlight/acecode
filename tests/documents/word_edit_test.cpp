// 覆盖 Word 的读取和修改指令(src/adapters/documents/word_*.cpp)。样例的内容见 tests/fixtures/documents/features.docx:
// 标题、目录、粗体 / 彩色 / 链接混排的一段、空段落、列表(第二项带修订)、嵌套表格、公式、脚注、批注、内容控件、文本框、分节。
#include "test_support/documents_fixture.hpp"
#include "documents/word_model.hpp"
#include "documents/word_edit.hpp"
#include "ooxml/xml_elements.hpp"

using namespace acecode_test::documents;

namespace {

constexpr const char* kBody = "word/document.xml";

std::string docx() { return fixture("features.docx"); }

// 第 n 段的 XML 原文。
std::string raw(const std::string& bytes, std::size_t number) {
    const auto package = open_word(bytes, nullptr);
    const auto document = load_word(*package, nullptr);
    return node_xml(*document->doc, document->paragraphs.at(number - 1).node);
}

std::string line(const std::string& bytes, std::size_t number) {
    auto text = word_text(bytes, number, number);
    const auto prefix = text.rfind(std::to_string(number), 0) == 0 ? 0 : text.find("\n" + std::to_string(number)) + 1;
    return text.substr(prefix, text.find('\n', prefix) - prefix);
}

std::size_t find_line(const std::string& bytes, const std::string& words) {
    const auto package = open_word(bytes, nullptr);
    const auto document = load_word(*package, nullptr);
    for (std::size_t i = 1; i <= document->paragraphs.size(); ++i) if (line(bytes, i).find(words) != std::string::npos) return i;
    ADD_FAILURE() << "no paragraph with " << words;
    return 1;
}

} // namespace

// 场景:读整份样例。期望:编号连续,空段落、表格和嵌套表格里的段落都有编号,表格里的写行列;文本框里的段落不编号;
// 修订里新插入的字读得到并标明有修订;图片、公式、脚注显示成记号。
TEST(DocumentsWordRead, NumbersEveryBodyParagraph) {
    const auto text = word_text(docx());
    EXPECT_EQ(text, "1 {Title}: 季度总结\n"
                    "2 {toc 1}: 一、经营情况\t1\n"
                    "3 {toc 2}: 二、分区数据\t1\n"
                    "4 {heading 1}: 一、经营情况\n"
                    "5: 本季度收入 1200 万元,同比增长 15%,详见 完整报告 一文。\n"
                    "6: \n"
                    "7 {List Paragraph; list level 1}: 华东区增长最快\n"
                    "8 {List Paragraph; list level 1; tracked changes}: 华南区持平,略有波动\n"
                    "9 {heading 2}: 二、分区数据\n"
                    "Table 1 (3 rows, 3 columns)\n"
                    "10 r1c1: 地区\n11 r1c2: 收入\n12 r1c3: 备注\n13 r2c1: 华东\n14 r2c2: 500\n15 r2c3: 第一\n16 r3c1: 华南\n17 r3c2: 300\n"
                    "Table 2 (1 rows, 2 columns)\n18 r1c1: 内层\n19 r1c2: \n"
                    "Table 1 (3 rows, 3 columns)\n20 r3c3: \n"
                    "End of table\n"
                    "21: 公式:[[equation]]\n"
                    "22: 带脚注的一句[[footnote]]。\n"
                    "23: 这句话有批注和修订。\n"
                    "24: 控件里的字:甲方,后面还有字\n"
                    "25: 图形后面的字[[text box]]\n"
                    "26: \n"
                    "27: 第二节的正文。\n");
}

// 场景:表格的单元格、单元格里的段落各套着一层内容控件(Office 自带模板大量这样写)。
// 期望:给预览的副本去掉这两层壳,编号书签和文字都还在;正文里的内容控件不动。
// 回归:预览库不认表格里的内容控件,整格显示成空白,也选不中。
TEST(DocumentsWordRead, PreviewCopyUnwrapsControlsInTables) {
    const auto source = Package::open(docx());
    auto body = *source->read(kBody);
    const std::string open = "<w:sdt><w:sdtPr/><w:sdtContent>";
    const std::string close = "</w:sdtContent></w:sdt>";
    const auto cell = body.find("<w:tc>");
    const auto cell_end = body.find("</w:tc>", cell) + 7;
    const auto paragraph = body.find("<w:p ", cell);
    const auto paragraph_end = body.find("</w:p>", paragraph) + 6;
    ASSERT_LT(paragraph_end, cell_end);
    body.insert(cell_end, close);
    body.insert(paragraph_end, close);
    body.insert(paragraph, open);
    body.insert(cell, open);
    source->write(kBody, body);
    const auto package = open_word(*source->save(), nullptr);
    const auto document = load_word(*package, nullptr);
    ASSERT_TRUE(document);
    const auto copy = word_preview_copy(*package, *document);
    ASSERT_TRUE(copy);
    const auto drawn = part_of(copy->bytes, kBody);
    const auto count = [](const std::string& text, const std::string& words) {
        std::size_t found = 0;
        for (auto at = text.find(words); at != std::string::npos; at = text.find(words, at + 1)) ++found;
        return found;
    };
    EXPECT_EQ(count(drawn, "<w:sdt>"), count(body, "<w:sdt>") - 2);
    EXPECT_NE(drawn.find("name=\"" + copy->prefix + "10\""), std::string::npos);
    EXPECT_NE(drawn.find("地区"), std::string::npos);
    // 脚注的序号是预览库画的,引用前的标记让页面知道那个数字不是原文。
    const auto mark = drawn.find("name=\"" + copy->prefix + "r0\"");
    ASSERT_NE(mark, std::string::npos);
    EXPECT_LT(drawn.find("footnoteReference", mark), drawn.find("</w:r>", mark));
    EXPECT_TRUE(acecode::ooxml::XmlDocument::parse(drawn));
}

// 场景:只读一段范围,以及内容超过上限。期望:编号与整份读取时相同;停下来时写明从哪里接着读。
TEST(DocumentsWordRead, ReadsARangeAndSaysWhereItStopped) {
    EXPECT_EQ(word_text(docx(), 4, 5).rfind("4 {heading 1}", 0), 0u);
    const auto package = open_word(docx(), nullptr);
    const auto document = load_word(*package, nullptr);
    const auto text = describe_word(*package, *document, 1, 27, 60);
    EXPECT_NE(text.find("(stopped here; continue with paragraphs \"3-27\")"), std::string::npos) << text;
}

// 场景:在有粗体、红字、链接、批注的一段里只改几个普通的字。
// 期望:只动 word/document.xml;粗体、红字、链接、批注标记都在原来的文字上;别的段落逐字节不变。
TEST(DocumentsWordEdit, KeepsFormattingAroundChangedWords) {
    const auto edited = edit_word(docx(), {{{"action", "set_text"}, {"paragraph", 5}, {"text", "本季度总收入 1200 万元,同比增长 15%,请看 完整报告 一文。"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(changed_parts(docx(), edited.bytes), std::set<std::string>{kBody});
    const auto xml = raw(edited.bytes, 5);
    EXPECT_NE(xml.find("<w:rPr><w:b/></w:rPr><w:t>1200 万元</w:t>"), std::string::npos) << xml;
    EXPECT_NE(xml.find("<w:color w:val=\"FF0000\"/></w:rPr><w:t>15%</w:t>"), std::string::npos);
    EXPECT_NE(xml.find("<w:rStyle w:val=\"ae\"/></w:rPr><w:t>完整报告</w:t></w:r></w:hyperlink>"), std::string::npos);
    EXPECT_NE(xml.find("<w:commentReference w:id=\"2\"/>"), std::string::npos);
    EXPECT_EQ(line(edited.bytes, 5), "5: 本季度总收入 1200 万元,同比增长 15%,请看 完整报告 一文。");
    for (const std::size_t other : {1, 4, 6, 8, 16, 25, 27}) EXPECT_EQ(raw(edited.bytes, other), raw(docx(), other)) << other;
    EXPECT_EQ(edited.result.after, "5: 本季度总收入 1200 万元,同比增长 15%,请看 完整报告 一文。\n");
}

// 场景:文字里带换行,把一段分成两段。期望:后一段沿用前一段的格式,编号往后顺延,结果里给出新编号;
// 复制出来的段落不带原来的 paraId(重号会让 Word 的批注串错地方)。
TEST(DocumentsWordEdit, SplitsAParagraphAtLineBreaks) {
    const auto edited = edit_word(docx(), {{{"action", "set_text"}, {"paragraph", 7}, {"text", "华东区增长\n最快"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(line(edited.bytes, 7), "7 {List Paragraph; list level 1}: 华东区增长");
    EXPECT_EQ(line(edited.bytes, 8), "8 {List Paragraph; list level 1}: 最快");
    EXPECT_NE(line(edited.bytes, 9).find("华南区持平"), std::string::npos);
    EXPECT_EQ(raw(edited.bytes, 8).find("paraId"), std::string::npos);
    EXPECT_NE(edited.result.after.find("8 {List Paragraph; list level 1}: 最快"), std::string::npos);
}

// 场景:标题末尾接着写一段。期望:新段落是正文样式,不是第二个标题(标题样式规定了下一段用正文)。
TEST(DocumentsWordEdit, ContinuesAHeadingWithBodyText) {
    const auto edited = edit_word(docx(), {{{"action", "set_text"}, {"paragraph", 4}, {"text", "一、经营情况\n接着写正文"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(line(edited.bytes, 5), "5: 接着写正文");
    // 网页里先在标题后面打了几个字、再回车,是一次存的:标题仍是标题,新段落仍是正文。
    const auto typed = edit_word(docx(), {{{"action", "set_text"}, {"paragraph", 4}, {"text", "一、经营情况综述\n"}}});
    ASSERT_TRUE(typed.result.ok) << typed.result.error;
    EXPECT_EQ(line(typed.bytes, 4), "4 {heading 1}: 一、经营情况综述");
    EXPECT_EQ(line(typed.bytes, 5), "5: ");
    // 在标题中间回车,两半都还是标题。
    const auto middle = edit_word(docx(), {{{"action", "set_text"}, {"paragraph", 4}, {"text", "一、\n经营情况"}}});
    EXPECT_EQ(line(middle.bytes, 5), "5 {heading 1}: 经营情况");
}

// 场景:一批里先插入、再删除、再改后面的段落,编号都按修改之前的文件写。
// 期望:每条都落在说的那一段上,不会因为前面插了一段就错位。
TEST(DocumentsWordEdit, NumbersMeanTheFileBeforeTheBatch) {
    const auto edited = edit_word(docx(), {{{"action", "insert_paragraphs"}, {"after", 1}, {"text", "作者:甲\n日期:今天"}},
                                           {{"action", "delete_paragraphs"}, {"paragraph", 6}, {"to", 7}},
                                           {{"action", "set_text"}, {"paragraph", 27}, {"text", "第二节改过了。"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(line(edited.bytes, 2), "2: 作者:甲") << word_text(edited.bytes, 1, 4);
    EXPECT_EQ(line(edited.bytes, 3), "3: 日期:今天");
    EXPECT_NE(line(edited.bytes, 8).find("华南区持平"), std::string::npos);
    EXPECT_EQ(line(edited.bytes, 27), "27: 第二节改过了。");
}

// 场景:查找替换跨过格式不同的几截文字。期望:换成新的字,数目写在结果里;找不到时整批不做。
TEST(DocumentsWordEdit, ReplacesTextAcrossRuns) {
    const auto edited = edit_word(docx(), {{{"action", "replace_text"}, {"find", "收入"}, {"replace", "营收"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(edited.result.done.front(), "replaced 2 occurrences");
    EXPECT_NE(line(edited.bytes, 5).find("本季度营收 1200 万元"), std::string::npos);
    EXPECT_EQ(line(edited.bytes, 11), "11 r1c2: 营收");
    const auto across = edit_word(docx(), {{{"action", "replace_text"}, {"find", "收入 1200"}, {"replace", "收入 1300"}}});
    EXPECT_NE(line(across.bytes, 5).find("收入 1300 万元"), std::string::npos);
    EXPECT_EQ(edit_word(docx(), {{{"action", "replace_text"}, {"find", "没有的字"}, {"replace", "x"}}}).result.error,
              "edit 1: \"没有的字\" was not found");
}

// 场景:只给段落里的两个字加粗,以及整段改字号和居中。期望:只有这两个字变粗;属性按 Word 要求的先后排列。
TEST(DocumentsWordEdit, FormatsPartOfAParagraph) {
    const auto edited = edit_word(docx(), {{{"action", "format"}, {"paragraph", 27}, {"match", "正文"}, {"bold", true}, {"color", "#0070C0"}},
                                           {{"action", "format"}, {"paragraph", 4}, {"size", 20}, {"align", "center"}, {"italic", true}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_NE(raw(edited.bytes, 27).find("第二节的</w:t></w:r><w:r><w:rPr><w:b/><w:bCs/><w:color w:val=\"0070C0\"/></w:rPr><w:t xml:space=\"preserve\">正文</w:t></w:r>"),
              std::string::npos) << raw(edited.bytes, 27);
    const auto heading = raw(edited.bytes, 4);
    EXPECT_NE(heading.find("<w:pStyle w:val=\"1\"/><w:jc w:val=\"center\"/><w:rPr><w:i/><w:iCs/><w:sz w:val=\"40\"/><w:szCs w:val=\"40\"/></w:rPr></w:pPr>"),
              std::string::npos) << heading;
}

// 场景:网页里选中的字用 match 加 start 指明是第几个看得见的字;同样的字前面还有一处;选区也可以从一段中间到下一段中间。
// 期望:只有选中的那一处变粗。只按文字找会把前面那处也改掉。
TEST(DocumentsWordEdit, FormatsExactlyTheSelectedText) {
    const auto base = edit_word(docx(), {{{"action", "set_text"}, {"paragraph", 27}, {"text", "甲乙 甲乙 丙"}},
                                         {{"action", "insert_paragraphs"}, {"after", 27}, {"text", "丁戊"}}}).bytes;
    const auto second = edit_word(base, {{{"action", "format"}, {"paragraph", 27}, {"match", "甲乙"}, {"start", 2}, {"bold", true}}});
    ASSERT_TRUE(second.result.ok) << second.result.error;
    const auto xml = raw(second.bytes, 27);
    EXPECT_NE(xml.find("甲乙 </w:t></w:r><w:r><w:rPr><w:b/><w:bCs/></w:rPr><w:t xml:space=\"preserve\">甲乙</w:t></w:r>"), std::string::npos) << xml;
    const auto across = edit_word(base, {{{"action", "format"}, {"paragraph", 27}, {"to", 28}, {"match", "丙丁"}, {"start", 4}, {"italic", true}}});
    ASSERT_TRUE(across.result.ok) << across.result.error;
    EXPECT_NE(raw(across.bytes, 27).find("<w:i/><w:iCs/></w:rPr><w:t xml:space=\"preserve\">丙</w:t>"), std::string::npos) << raw(across.bytes, 27);
    EXPECT_NE(raw(across.bytes, 28).find("<w:i/><w:iCs/></w:rPr><w:t xml:space=\"preserve\">丁</w:t>"), std::string::npos) << raw(across.bytes, 28);
    EXPECT_EQ(raw(across.bytes, 28).find("<w:i/><w:iCs/></w:rPr><w:t xml:space=\"preserve\">丁戊"), std::string::npos);
}

// 场景:光标在段首按退格,把一段接到前一段末尾;前一段是空的;选中几段中间的文字删掉(改两头、删中间、再接起来)。
// 期望:接过来的字保留自己的粗体和颜色,段落样式照前一段;前一段是空的就只去掉空段;隔着表格、分节处、有修订的不接。
TEST(DocumentsWordEdit, JoinsAParagraphToTheOneBefore) {
    const auto joined = edit_word(docx(), {{{"action", "join_paragraph"}, {"paragraph", 5}}});
    ASSERT_TRUE(joined.result.ok) << joined.result.error;
    EXPECT_EQ(line(joined.bytes, 4), "4 {heading 1}: 一、经营情况本季度收入 1200 万元,同比增长 15%,详见 完整报告 一文。");
    EXPECT_NE(raw(joined.bytes, 4).find("<w:color w:val=\"FF0000\"/></w:rPr><w:t>15%</w:t>"), std::string::npos) << raw(joined.bytes, 4);
    EXPECT_EQ(raw(joined.bytes, 5), raw(docx(), 6));

    const auto empty = edit_word(docx(), {{{"action", "join_paragraph"}, {"paragraph", 7}}});
    ASSERT_TRUE(empty.result.ok) << empty.result.error;
    EXPECT_EQ(raw(empty.bytes, 6), raw(docx(), 7)); // 列表项没有变成空段落的样式

    const auto across = edit_word(docx(), {{{"action", "set_text"}, {"paragraph", 4}, {"text", "一、"}},
                                           {{"action", "set_text"}, {"paragraph", 7}, {"text", "最快"}},
                                           {{"action", "delete_paragraphs"}, {"paragraph", 5}, {"to", 6}},
                                           {{"action", "join_paragraph"}, {"paragraph", 7}}});
    ASSERT_TRUE(across.result.ok) << across.result.error;
    EXPECT_EQ(line(across.bytes, 4), "4 {heading 1}: 一、最快");
    EXPECT_NE(line(across.bytes, 5).find("华南区持平"), std::string::npos);

    const auto refused = [](std::size_t number) { return edit_word(docx(), {{{"action", "join_paragraph"}, {"paragraph", number}}}).result.error; };
    EXPECT_NE(refused(1).find("has no paragraph right before it"), std::string::npos) << refused(1);
    EXPECT_NE(refused(8).find("tracked changes"), std::string::npos) << refused(8);
    const auto after_table = find_line(docx(), "[[equation]]");
    EXPECT_FALSE(refused(after_table).empty());
}

// 场景:换成文档里已有的样式、换成还没加进来的内置标题样式、写一个不存在的样式名。
// 期望:前两种都行(内置标题自动补进样式表);不存在的说明有哪些可用。
TEST(DocumentsWordEdit, ChangesParagraphStyles) {
    const auto edited = edit_word(docx(), {{{"action", "set_style"}, {"paragraph", 27}, {"style", "Heading 1"}},
                                           {{"action", "set_style"}, {"paragraph", 6}, {"style", "heading 4"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(line(edited.bytes, 27), "27 {heading 1}: 第二节的正文。");
    EXPECT_EQ(line(edited.bytes, 6), "6 {heading 4}: ");
    EXPECT_NE(edit_word(docx(), {{{"action", "set_style"}, {"paragraph", 1}, {"style", "不存在"}}}).result.error.find("there is no paragraph style"),
              std::string::npos);
}

// 场景:要改的地方系统改不稳。期望:逐条说清原因,文件一点不动:
// 带修订的段落、目录、公式记号被删、单元格里唯一的段落、带分节的段落、编号超出范围。
TEST(DocumentsWordEdit, RefusesWhatItCannotDoSafely) {
    const auto error = [](const json& one) {
        const auto edited = edit_word(docx(), json::array({one}));
        EXPECT_FALSE(edited.result.ok);
        EXPECT_TRUE(edited.bytes.empty());
        return edited.result.error;
    };
    EXPECT_EQ(error({{"action", "set_text"}, {"paragraph", 8}, {"text", "华南"}}),
              "edit 1: paragraph 8: it has tracked changes; accept or reject them in Word first");
    EXPECT_NE(error({{"action", "replace_text"}, {"find", "略有"}, {"replace", "稍有"}}).find("tracked changes"), std::string::npos);
    EXPECT_NE(error({{"action", "delete_paragraphs"}, {"paragraph", 8}}).find("tracked changes"), std::string::npos);
    EXPECT_NE(error({{"action", "set_text"}, {"paragraph", 2}, {"text", "新目录"}}).find("filled in automatically"), std::string::npos);
    EXPECT_NE(error({{"action", "delete_paragraphs"}, {"paragraph", 2}}).find("one end of a field"), std::string::npos);
    EXPECT_NE(error({{"action", "set_text"}, {"paragraph", 21}, {"text", "公式没了"}}).find("equation has to stay"), std::string::npos);
    EXPECT_NE(error({{"action", "delete_paragraphs"}, {"paragraph", 13}}).find("last one in its table cell"), std::string::npos);
    EXPECT_NE(error({{"action", "delete_paragraphs"}, {"paragraph", 26}}).find("ends a section"), std::string::npos);
    EXPECT_EQ(error({{"action", "set_text"}, {"paragraph", 99}, {"text", "x"}}), "edit 1: there is no paragraph 99; the document has 27");
}

// 场景:记号留着,只改它旁边的字。期望:公式、脚注、文本框原样留在原处。
TEST(DocumentsWordEdit, EditsAroundMarks) {
    const auto edited = edit_word(docx(), {{{"action", "set_text"}, {"paragraph", 21}, {"text", "勾股定理:[[equation]](直角三角形)"}},
                                           {{"action", "set_text"}, {"paragraph", 22}, {"text", "带脚注的句子[[footnote]]。"}},
                                           {{"action", "set_text"}, {"paragraph", 24}, {"text", "控件里的字:乙方,后面还有字"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(line(edited.bytes, 21), "21: 勾股定理:[[equation]](直角三角形)");
    EXPECT_EQ(line(edited.bytes, 22), "22: 带脚注的句子[[footnote]]。");
    EXPECT_NE(raw(edited.bytes, 24).find("<w:sdtContent><w:r><w:t xml:space=\"preserve\">乙方"), std::string::npos) << raw(edited.bytes, 24);
}

// 场景:五条里第三条不行。期望:整批不做,指出是第三条。
TEST(DocumentsWordEdit, OneFailureCancelsTheBatch) {
    json edits = json::array();
    for (const int number : {1, 5, 77, 7, 27}) edits.push_back({{"action", "set_text"}, {"paragraph", number}, {"text", "改"}});
    const auto edited = edit_word(docx(), edits);
    EXPECT_FALSE(edited.result.ok);
    EXPECT_EQ(edited.result.error.rfind("edit 3: ", 0), 0u);
}

// 场景:文档设了「限制编辑」,或者开着「修订」。期望:前者整份拒绝;后者照改,但说明这次修改没有记成修订。
TEST(DocumentsWordEdit, RespectsDocumentSettings) {
    const json one = {{{"action", "set_text"}, {"paragraph", 27}, {"text", "改过"}}};
    const auto limited = with_part_change(docx(), "word/settings.xml", "<w:zoom", "<w:documentProtection w:edit=\"readOnly\" w:enforcement=\"1\"/><w:zoom");
    EXPECT_NE(edit_word(limited, one).result.error.find("Restrict Editing"), std::string::npos);
    const auto tracked = with_part_change(docx(), "word/settings.xml", "<w:zoom", "<w:trackRevisions/><w:zoom");
    const auto edited = edit_word(tracked, one);
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    ASSERT_EQ(edited.result.warnings.size(), 1u);
}

// 场景:文件里的文字带首尾空格但没标 xml:space="preserve"。期望:照 Word 的读法去掉 ——
// 不去的话,改这一段时会把 Word 里看不见的空格写成真的空格。
TEST(DocumentsWordRead, IgnoresSpacesWordIgnores) {
    const auto source = with_part_change(docx(), kBody, "<w:t>第二节的正文。</w:t>", "<w:t>  第二节 的正文\n </w:t></w:r><w:r><w:t xml:space=\"preserve\"> 完 </w:t>");
    EXPECT_EQ(line(source, 27), "27: 第二节 的正文 完 ");
}

// 场景:网页要的段落清单。期望:编号与工具相同;有修订、公式、自动内容的写明不能改的种类。
TEST(DocumentsWordRead, OutlineNamesParagraphsThatCannotBeEdited) {
    const auto package = open_word(docx(), nullptr);
    const auto document = load_word(*package, nullptr);
    const auto list = word_outline(*document).at("paragraphs");
    ASSERT_EQ(list.size(), 27u);
    EXPECT_EQ(list[7].value("locked", ""), "revision");
    EXPECT_EQ(list[20].value("locked", ""), "equation");
    EXPECT_EQ(list[1].value("locked", ""), "generated");
    EXPECT_FALSE(list[4].contains("locked"));
    EXPECT_EQ(list[17].at("cell"), json({2, 1, 1}));
    const auto styles = word_outline(*document).at("styles");
    const auto heading = std::find_if(styles.begin(), styles.end(), [](const json& style) { return style.at("name") == "heading 1"; });
    ASSERT_NE(heading, styles.end());
    EXPECT_EQ(heading->value("next", ""), "a"); // 标题后面接正文,网页分段时照这个来
}

// 场景:样例之外的真实文档,由环境变量 ACE_DOCUMENTS_SAMPLES 指定目录,平时跳过。
// 期望:每份都能读;改第一处能改的文字、插一段、改格式、加批注之后没有新问题。
TEST(DocumentsWordSamples, EditsEveryDocumentInAFolder) {
    const char* folder = std::getenv("ACE_DOCUMENTS_SAMPLES");
    if (!folder) GTEST_SKIP() << "set ACE_DOCUMENTS_SAMPLES to a folder of .docx files";
    for (const auto& entry : std::filesystem::directory_iterator(folder)) {
        if (entry.path().extension() != ".docx") continue;
        SCOPED_TRACE(entry.path().filename().u8string());
        const auto source = read_bytes(entry.path());
        const auto package = open_word(source, nullptr);
        const auto document = package ? load_word(*package, nullptr) : std::nullopt;
        if (!document || document->paragraphs.empty()) continue;
        const auto list = word_outline(*document).at("paragraphs");
        auto bytes = source;
        int done = 0;
        int added = 0;
        for (const auto& item : list) {
            if (done >= 10) break;
            const auto text = item.at("text").get<std::string>();
            if (item.contains("locked") || text.empty() || text.find("[[") != std::string::npos) continue;
            const auto number = item.at("n").get<int>() + added;
            const auto edited = edit_word(bytes, {{{"action", "set_text"}, {"paragraph", number}, {"text", text + "(改过)"}},
                                                  {{"action", "insert_paragraphs"}, {"after", number}, {"text", "新的一段"}},
                                                  {{"action", "format"}, {"paragraph", number}, {"bold", true}, {"size", 15}, {"align", "center"}},
                                                  {{"action", "set_style"}, {"paragraph", number}, {"style", "heading 2"}},
                                                  {{"action", "add_comment"}, {"paragraph", number}, {"text", "核对一下"}},
                                                  {{"action", "add_comment"}, {"paragraph", number}, {"match", "改过"}, {"text", "只批这两个字"}}});
            EXPECT_TRUE(edited.result.ok) << number << ": " << edited.result.error;
            if (edited.bytes.empty()) continue;
            EXPECT_EQ(line(edited.bytes, number).substr(line(edited.bytes, number).find(": ") + 2), text + "(改过)");
            bytes = edited.bytes;
            ++added;
            if (++done % 2) continue;
            const auto joined = edit_word(bytes, {{{"action", "join_paragraph"}, {"paragraph", number + 1}}});
            const bool section_end = joined.result.error.find("ends a section") != std::string::npos; // 后面是分节符的本来就不能合并
            EXPECT_TRUE(joined.result.ok || section_end) << number << ": " << joined.result.error;
            if (joined.bytes.empty()) continue;
            EXPECT_EQ(line(joined.bytes, number).substr(line(joined.bytes, number).find(": ") + 2), text + "(改过)新的一段");
            bytes = joined.bytes;
            --added;
        }
        if (const char* out = std::getenv("ACE_DOCUMENTS_OUT"); out && done) {
            const auto name = "sample-" + entry.path().filename().string();
            std::ofstream(std::filesystem::path(out) / name, std::ios::binary) << bytes;
            std::ofstream(std::filesystem::path(out) / (name + ".json"), std::ios::binary) << contents(DocumentKind::Word, bytes).dump();
        }
    }
}
