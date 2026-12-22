// 覆盖对话里的 docx_read / docx_edit / xlsx_read / xlsx_edit 四个工具。指令本身的行为在 tests/documents/。
#include "tool/documents_tool.hpp"

#include "test_support/documents_fixture.hpp"
#include "tool/file_read_tool.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>

namespace fs = std::filesystem;
using namespace acecode;
using nlohmann::json;

namespace {

class DocumentsTool : public testing::Test {
protected:
    void SetUp() override {
        root = fs::temp_directory_path() / ("ace-documents-tool-" + std::to_string(std::random_device{}()));
        fs::create_directories(root);
        const auto fixtures = fs::path(__FILE__).parent_path().parent_path() / "fixtures/documents";
        word = root / path_from_utf8("总结.docx");
        sheet = root / path_from_utf8("销售.xlsx");
        fs::copy_file(fixtures / "features.docx", word);
        fs::copy_file(fixtures / "features.xlsx", sheet);
        context.cwd = path_to_utf8(root);
    }
    void TearDown() override {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
    static std::string read(const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
    ToolResult run(const ToolImpl& tool, const json& arguments) { return tool.execute(arguments.dump(), context); }
    static std::string revision_in(const std::string& output) {
        const auto at = output.find("revision: ");
        return at == std::string::npos ? std::string{} : output.substr(at + 10, output.find('\n', at) - at - 10);
    }

    fs::path root;
    fs::path word;
    fs::path sheet;
    ToolContext context;
};

} // namespace

// 场景:用会话目录下的相对路径读,带中文文件名。期望:给出版本号(内容摘要的开头)和正文;可以只读一段。
TEST_F(DocumentsTool, ReadsWithRevision) {
    const auto all = run(create_docx_read_tool(), {{"file_path", "总结.docx"}});
    ASSERT_TRUE(all.success) << all.output;
    EXPECT_EQ(all.output.rfind("revision: " + sha256_hex(read(word)).substr(0, 12) + "\n27 paragraphs\n\n1 {Title}: 季度总结\n", 0), 0u) << all.output;
    const auto part = run(create_docx_read_tool(), {{"file_path", "总结.docx"}, {"paragraphs", "27"}});
    EXPECT_NE(part.output.find("\n\n27: 第二节的正文。\n"), std::string::npos) << part.output;
    EXPECT_FALSE(run(create_docx_read_tool(), {{"file_path", "总结.docx"}, {"paragraphs", "40"}}).success);
    const auto cells = run(create_xlsx_read_tool(), {{"file_path", "销售.xlsx"}, {"sheet", "汇总 表"}, {"range", "A1:B2"}});
    ASSERT_TRUE(cells.success) << cells.output;
    EXPECT_NE(cells.output.find("A1: 引用 | B1: =销售!B8*2 → 90"), std::string::npos) << cells.output;
    EXPECT_NE(run(create_xlsx_read_tool(), {{"file_path", "销售.xlsx"}, {"sheet", "没有"}}).output.find("销售, 汇总 表"), std::string::npos);
}

// 场景:连着改两次,第二次用上一次结果里的版本号;再用最早的版本号改。
// 期望:前两次成功并先存检查点;最后一次拒绝并要求重新读 —— 段落编号可能已经变了,不能按旧编号去改。
TEST_F(DocumentsTool, EditsOnlyTheRevisionThatWasRead) {
    std::vector<std::string> checkpoints;
    context.track_file_write_before = [&checkpoints](const std::string& path) { checkpoints.push_back(path); };
    const auto first = revision_in(run(create_docx_read_tool(), {{"file_path", "总结.docx"}}).output);
    const auto edit = [this](const std::string& revision, const std::string& text) {
        return run(create_docx_edit_tool(), {{"file_path", "总结.docx"}, {"revision", revision}, {"edits", {{{"action", "set_text"}, {"paragraph", 27}, {"text", text}}}}});
    };
    const auto one = edit(first, "改一次");
    ASSERT_TRUE(one.success) << one.output;
    EXPECT_NE(one.output.find("Now:\n27: 改一次"), std::string::npos) << one.output;
    const auto two = edit(revision_in(one.output), "改两次");
    ASSERT_TRUE(two.success) << two.output;
    const auto saved = read(word);
    const auto stale = edit(first, "用旧编号");
    EXPECT_FALSE(stale.success);
    EXPECT_NE(stale.output.find("Read it again"), std::string::npos) << stale.output;
    EXPECT_FALSE(edit("", "没给版本").success);
    EXPECT_FALSE(edit(first.substr(0, 3), "版本太短").success);
    EXPECT_EQ(read(word), saved);
    EXPECT_EQ(checkpoints, (std::vector<std::string>{path_to_utf8(word), path_to_utf8(word)}));
}

// 场景:几条里有一条不行。期望:文件逐字节不变,说清哪一条;不登记检查点。
TEST_F(DocumentsTool, FailedBatchLeavesTheFileAlone) {
    bool tracked = false;
    context.track_file_write_before = [&tracked](const std::string&) { tracked = true; };
    const auto before = read(sheet);
    const auto result = run(create_xlsx_edit_tool(), {{"file_path", "销售.xlsx"}, {"revision", sha256_hex(before)}, {"edits",
        {{{"action", "set_cells"}, {"sheet", "销售"}, {"cell", "B2"}, {"values", {{1}}}}, {{"action", "set_cells"}, {"sheet", "销售"}, {"cell", "H1"}, {"values", {{"x"}}}}}}});
    EXPECT_FALSE(result.success);
    EXPECT_NE(result.output.find("edit 2: 销售!H1 is inside the merged cells G1:H1; write to G1 instead. Nothing was changed."), std::string::npos) << result.output;
    EXPECT_EQ(read(sheet), before);
    EXPECT_FALSE(tracked);
}

// 场景:文件里本来就有别人写的批注,AI 读这份文件、改了批注所在的段落和单元格。
// 期望:读取结果里没有批注的内容(不会被当成用户的要求);存回去之后批注原样还在,标记还在原来的文字上。
TEST_F(DocumentsTool, LeavesTheCommentsInTheFileAlone) {
    using namespace acecode_test::documents;
    const auto word_before = read(word);
    const auto sheet_before = read(sheet);
    EXPECT_EQ(run(create_docx_read_tool(), {{"file_path", "总结.docx"}}).output.find("数字核对过吗"), std::string::npos);
    const auto edited = run(create_docx_edit_tool(), {{"file_path", "总结.docx"}, {"revision", sha256_hex(word_before)}, {"edits",
        {{{"action", "replace_text"}, {"paragraph", 5}, {"find", "1200"}, {"replace", "1300"}}}}});
    ASSERT_TRUE(edited.success) << edited.output;
    EXPECT_EQ(changed_parts(word_before, read(word)), std::set<std::string>{"word/document.xml"});
    EXPECT_NE(part_of(read(word), "word/document.xml").find("<w:commentReference w:id=\"2\"/>"), std::string::npos);
    const auto filled = run(create_xlsx_edit_tool(), {{"file_path", "销售.xlsx"}, {"revision", sha256_hex(sheet_before)}, {"edits",
        {{{"action", "set_cells"}, {"sheet", "销售"}, {"cell", "B4"}, {"values", 7}}}}});
    ASSERT_TRUE(filled.success) << filled.output;
    for (const auto& part : changed_parts(sheet_before, read(sheet))) EXPECT_EQ(part.find("omment"), std::string::npos) << part;
}

// 场景:旧格式、加密文件、别的扩展名、不存在的文件。期望:说清原因,文件不变。
TEST_F(DocumentsTool, ExplainsFilesItCannotOpen) {
    std::ofstream(root / "old.docx", std::ios::binary) << std::string("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) << std::string(600, '\0');
    EXPECT_NE(run(create_docx_read_tool(), {{"file_path", "old.docx"}}).output.find("password protected or in an old Word format"), std::string::npos);
    EXPECT_NE(run(create_docx_read_tool(), {{"file_path", "销售.xlsx"}}).output.find("Only .docx files are supported"), std::string::npos);
    EXPECT_NE(run(create_xlsx_read_tool(), {{"file_path", "总结.docx"}}).output.find("Only .xlsx and .xlsm files are supported"), std::string::npos);
    EXPECT_FALSE(run(create_xlsx_edit_tool(), {{"file_path", "没有.xlsx"}, {"revision", "x"}, {"edits", json::array()}}).success);
}

// 场景:用读文本的工具打开 Word / Excel 文件。期望:报错里指出该用哪个工具,省得模型去写脚本解包。
TEST_F(DocumentsTool, FileReadPointsToTheRightTool) {
    EXPECT_NE(run(create_file_read_tool(), {{"file_path", path_to_utf8(word)}}).output.find("docx_read"), std::string::npos);
    EXPECT_NE(run(create_file_read_tool(), {{"file_path", path_to_utf8(sheet)}}).output.find("xlsx_read"), std::string::npos);
    EXPECT_EQ(office_reader_name("a.PPTX"), "pptx_read");
    EXPECT_EQ(office_reader_name("a.xlsm"), "xlsx_read");
    EXPECT_EQ(office_reader_name("a.txt"), "");
}

// 场景:四个工具的说明和参数随每次请求发给模型。期望:合计不超过 8 KB;能改的动作都写在参数里。
TEST_F(DocumentsTool, DefinitionsStaySmall) {
    std::size_t bytes = 0;
    for (const auto& tool : {create_docx_read_tool(), create_docx_edit_tool(), create_xlsx_read_tool(), create_xlsx_edit_tool()}) {
        bytes += tool.definition.name.size() + tool.definition.description.size() + tool.definition.parameters.dump().size();
    }
    EXPECT_LE(bytes, 8u * 1024) << bytes;
    EXPECT_TRUE(create_docx_read_tool().is_read_only);
    EXPECT_FALSE(create_xlsx_edit_tool().is_read_only);
}
