#pragma once

// Word / Excel 测试共用:样例文件、照工具的做法执行一串指令再重新打开。
// 样例由本机 Word / Excel 生成,已清掉个人信息。
// 设了环境变量 ACE_DOCUMENTS_OUT(目录)时,每个用例把存出的文件留在那里,拿去用真 Word / Excel 打开。
#include "documents/document_check.hpp"
#include "documents/office_edits.hpp"
#include "documents/sheet_comments.hpp"
#include "documents/sheet_read.hpp"
#include "documents/word_comments.hpp"
#include "documents/word_read.hpp"
#include "documents/workbook.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace acecode_test::documents {

using namespace acecode::documents;
using nlohmann::json;

inline std::string read_bytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

inline std::string fixture(const char* name) {
    return read_bytes(std::filesystem::path(__FILE__).parent_path().parent_path() / "fixtures/documents" / name);
}

inline std::string part_of(const std::string& bytes, const std::string& part) {
    const auto package = Package::open(bytes);
    return package ? package->read(part).value_or("") : std::string{};
}

// 把某个部件里的一处文字换掉,用来造特殊情况;找不到就让用例失败。
inline std::string with_part_change(const std::string& bytes, const std::string& part, const std::string& find, const std::string& replacement) {
    const auto package = Package::open(bytes);
    auto text = package->read(part).value_or("");
    const auto at = text.find(find);
    EXPECT_NE(at, std::string::npos) << part << " has no " << find;
    if (at == std::string::npos) return bytes;
    package->write(part, text.replace(at, find.size(), replacement));
    return package->save().value_or("");
}

// 内容与 before 不同(含新增、删除)的部件。
inline std::set<std::string> changed_parts(const std::string& before, const std::string& after) {
    const auto a = Package::open(before);
    const auto b = Package::open(after);
    std::set<std::string> out;
    for (const auto& part : a->parts()) if (!b->has(part) || a->read(part) != b->read(part)) out.insert(part);
    for (const auto& part : b->parts()) if (!a->has(part)) out.insert(part);
    return out;
}

// 我们自己读到的内容,拿去与真 Word / Excel 读到的逐项比对。
inline json contents(DocumentKind kind, const std::string& bytes) {
    json out = json::object();
    const auto package = Package::open(bytes);
    if (kind == DocumentKind::Word) {
        const auto document = load_word(*package, nullptr);
        const auto outline = word_outline(*document);
        for (const auto& item : outline.at("paragraphs")) out["paragraphs"].push_back(item.at("text"));
        out["comments"] = comments_json(word_comments(*package, *document));
        return out;
    }
    const auto workbook = Workbook::load(*package, nullptr);
    out[""] = comments_json(sheet_comments(*package, *workbook)); // 工作表名不会是空的
    for (std::size_t i = 0; i < workbook->sheets().size(); ++i) {
        const auto* sheet = workbook->sheet(static_cast<int>(i));
        if (!sheet) continue;
        auto& cells = out[workbook->sheets()[i].name] = json::object();
        for (const auto& item : sheet->cells()) {
            const auto value = workbook->value(*sheet, item);
            const bool number = value.kind == CellValue::Kind::Number || value.kind == CellValue::Kind::Bool;
            cells[cell_name(item.at)] = {workbook->formula(*sheet, item), number ? exact_number(value.number) : value.text};
        }
    }
    return out;
}

// 设了 ACE_DOCUMENTS_OUT 时留一份存出的文件,连同我们读到的内容。
inline void keep_output(DocumentKind kind, const std::string& bytes) {
    const auto* test = testing::UnitTest::GetInstance()->current_test_info();
    // 批量样本的用例只留每份文件的最后结果,由它自己存。
    const bool samples = std::string(test->name()).rfind("EditsEvery", 0) == 0;
    if (const char* folder = std::getenv("ACE_DOCUMENTS_OUT"); folder && !samples && !bytes.empty()) {
        static int number = 0;
        const auto name = std::string(test->name()) + "-" + std::to_string(++number) + (kind == DocumentKind::Word ? ".docx" : ".xlsx");
        std::ofstream(std::filesystem::path(folder) / name, std::ios::binary) << bytes;
        std::ofstream(std::filesystem::path(folder) / (name + ".json"), std::ios::binary) << contents(kind, bytes).dump();
    }
}

struct Edited {
    DocumentEditResult result;
    std::string bytes; // 通过了存盘前检查的新文件;失败时为空
};

inline Edited edit(DocumentKind kind, const std::string& source, const json& edits) {
    Edited out;
    std::string error;
    // 只有一条时,初始化列表会被当成这一条本身。
    const auto list = edits.is_object() ? json::array({edits}) : edits;
    auto next = apply_document_edits(kind, source, list, {}, out.result, error);
    EXPECT_EQ(error, "");
    if (!next) return out;
    auto checked = check_for_save(std::move(*next), source);
    EXPECT_EQ(checked.error, "");
    EXPECT_TRUE(checked.problems.empty()) << checked.problems.front();
    out.bytes = std::move(checked.bytes);
    keep_output(kind, out.bytes);
    return out;
}

inline Edited edit_word(const std::string& source, const json& edits) { return edit(DocumentKind::Word, source, edits); }
inline Edited edit_sheet(const std::string& source, const json& edits) { return edit(DocumentKind::Sheet, source, edits); }

// 整份 Word 正文的说明。
inline std::string word_text(const std::string& bytes, std::size_t first = 1, std::size_t last = 100000) {
    std::string error;
    const auto package = open_word(bytes, &error);
    const auto document = package ? load_word(*package, &error) : std::nullopt;
    EXPECT_TRUE(document) << error;
    return document ? describe_word(*package, *document, first, last, 1 << 20) : std::string{};
}

// 一格的内容,写法与 xlsx_read 相同,例如 "=SUM(B2:B5) → 45"。
inline std::string cell(const std::string& bytes, const std::string& sheet, const std::string& address) {
    const auto package = Package::open(bytes);
    std::string error;
    const auto workbook = package ? Workbook::load(*package, &error) : nullptr;
    if (!workbook) return "unreadable: " + error;
    const auto text = describe_cells(*workbook, workbook->find_sheet(sheet), *parse_range(address), 1 << 20);
    const auto at = text.find(": ");
    return at == std::string::npos ? std::string{} : text.substr(at + 2, text.size() - at - 3);
}

// 一个简单的工作簿:每张表给出 sheetData 里的内容(以及可选的后续元素)。
struct SimpleSheet {
    std::string name;
    std::string rows;
    std::string rest;
};
inline std::string simple_workbook(const std::vector<SimpleSheet>& sheets, const std::string& workbook_rest = "", const std::string& properties = "",
                                   const std::string& styles = "") {
    const std::string kHead = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
    const std::string kMain = "http://schemas.openxmlformats.org/spreadsheetml/2006/main";
    const std::string kRel = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    std::string types = kHead + "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" "
        "ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>";
    std::string list;
    std::string links;
    std::vector<std::pair<std::string, std::string>> parts;
    for (std::size_t i = 0; i < sheets.size(); ++i) {
        const auto id = std::to_string(i + 1);
        types += "<Override PartName=\"/xl/worksheets/sheet" + id + ".xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>";
        list += "<sheet name=\"" + sheets[i].name + "\" sheetId=\"" + id + "\" r:id=\"rId" + id + "\"/>";
        links += "<Relationship Id=\"rId" + id + "\" Type=\"" + kRel + "/worksheet\" Target=\"worksheets/sheet" + id + ".xml\"/>";
        parts.emplace_back("xl/worksheets/sheet" + id + ".xml",
            kHead + "<worksheet xmlns=\"" + kMain + "\" xmlns:r=\"" + kRel + "\"><sheetData>" + sheets[i].rows + "</sheetData>" + sheets[i].rest + "</worksheet>");
    }
    if (!styles.empty()) {
        types += "<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>";
        links += "<Relationship Id=\"rIdS\" Type=\"" + kRel + "/styles\" Target=\"styles.xml\"/>";
        parts.emplace_back("xl/styles.xml", kHead + styles);
    }
    const std::string kPackageRels = "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
    std::vector<std::pair<std::string, std::string>> all{
        {"[Content_Types].xml", types + "</Types>"},
        {"_rels/.rels", kHead + kPackageRels + "<Relationship Id=\"rId1\" Type=\"" + kRel + "/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>"},
        {"xl/workbook.xml", kHead + "<workbook xmlns=\"" + kMain + "\" xmlns:r=\"" + kRel + "\">" + properties + "<sheets>" + list + "</sheets>" + workbook_rest + "</workbook>"},
        {"xl/_rels/workbook.xml.rels", kHead + kPackageRels + links + "</Relationships>"}};
    all.insert(all.end(), parts.begin(), parts.end());
    return acecode::ooxml::make_package(all);
}

} // namespace acecode_test::documents
