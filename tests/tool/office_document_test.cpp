// 覆盖读、改、存一份 Office 文件的共用入口(src/adapters/tool/office_document.cpp)。页面里的保存和对话工具都走这里。
// 一旦回归:两边同时改同一份 docx / xlsx,后存的盖掉先存的;或者用户刚在 Excel 里存的内容被我们的旧内容盖掉。
#include "tool/office_document.hpp"

#include "ooxml/document_file.hpp"
#include "test_support/utils/concurrency_gate.hpp"
#include "test_support/utils/file_replacement.hpp"
#include "utils/joining_thread.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

#include <fstream>
#include <memory>
#include <random>

using namespace acecode;
using namespace std::chrono_literals;
using Status = DocumentUpdate::Status;

namespace {

class OfficeDocument : public testing::Test {
protected:
    void SetUp() override {
        std::filesystem::create_directories(root);
        write("旧内容");
    }
    void TearDown() override {
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    }
    void write(const std::string& bytes) const { std::ofstream(file, std::ios::binary) << bytes; }
    std::string read() const { return ooxml::read_document_bytes(file).value_or("(读不了)"); }

    // 在现有内容后面接上 text;while_editing 在算新内容的时候调用。
    DocumentUpdateRequest append(const std::string& text, std::function<void()> while_editing = {}) const {
        DocumentUpdateRequest request;
        request.path = path_to_utf8(file);
        request.expected_revision = sha256_hex(read());
        request.change = [text, while_editing](const std::string& current, std::string&) {
            if (while_editing) while_editing();
            return std::optional<std::string>(current + text);
        };
        request.prepare = [](std::string next, const std::string&) { return PreparedDocument{std::move(next), {}, {}}; };
        return request;
    }

    std::filesystem::path root = std::filesystem::temp_directory_path() / ("ace-office-document-" + std::to_string(std::random_device{}()));
    std::filesystem::path file = root / path_from_utf8("预算.xlsx");
};

} // namespace

// 场景:我们正在算新内容(大一点的工作簿要半秒),用户在 Excel 或 WPS 里存了一次。外部程序不认我们的锁。
// 期望:放弃这次修改,报文件变了,给出现在的版本;用户存的内容一个字节不少。
// 回归表现:报存好了,用户刚存的那一次没了。
TEST_F(OfficeDocument, AnOutsideSaveDuringAnEditIsNotOverwritten) {
    const auto update = update_document_file(append("我们改的", [this] { write("用户在 Excel 里存的"); }));
    EXPECT_EQ(update.status, Status::Conflict);
    EXPECT_FALSE(update.written);
    EXPECT_EQ(update.revision, sha256_hex("用户在 Excel 里存的"));
    EXPECT_EQ(read(), "用户在 Excel 里存的");
}

#ifdef _WIN32
// 场景:换文件之前复查的那一刻,杀毒软件独占着文件,十来毫秒后放开。
// 期望:等它放开再查,存盘照样成功。回归表现:报「被别的程序占用」。
TEST_F(OfficeDocument, AShortHoldBeforeReplacingIsWaitedOut) {
    JoiningThread scanner;
    auto request = append("我们改的");
    request.before_write = [this, &scanner] {
        const HANDLE held = ::CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        ASSERT_NE(held, INVALID_HANDLE_VALUE);
        scanner = JoiningThread([held] {
            ::Sleep(10);
            ::CloseHandle(held);
        });
    };
    EXPECT_EQ(update_document_file(request).status, Status::Saved);
    EXPECT_EQ(read(), "旧内容我们改的");
}

// 场景:页面和对话工具拿着同一个版本改同一份文件。工具已经读了内容、正在改;页面这时才来取锁,而文件恰好在被别的程序
// 整份替换(内容没变),规整路径走到一半名字就变了。
// 期望:页面等工具存完再读,发现版本变了,报文件变了;工具的修改还在。
// 回归表现:页面拿到以临时名为键的另一把锁,两边都从旧内容改起、都报存好了,后存的盖掉先存的。
TEST_F(OfficeDocument, TwoEditorsNeverBothSaveOverTheSameContent) {
    test::ConcurrencyGate tool_is_editing;
    test::ConcurrencyGate page_is_editing;
    DocumentUpdate by_tool;
    DocumentUpdate by_page;
    const auto tool = append("工具改的", [&tool_is_editing, &page_is_editing] {
        tool_is_editing.open();
        page_is_editing.wait(500ms); // 锁对的话页面进不来,等满半秒
    });
    const auto page = append("页面改的", [&page_is_editing] { page_is_editing.open(); });
    std::unique_ptr<test::ReplacedWhileResolving> outside_save;
    {
        JoiningThread first([&by_tool, &tool] { by_tool = update_document_file(tool); });
        ASSERT_TRUE(tool_is_editing.wait());
        outside_save = std::make_unique<test::ReplacedWhileResolving>(file, test::ReplacedWhileResolving::Stage::InPlace);
        JoiningThread second([&by_page, &page] { by_page = update_document_file(page); });
    }
    EXPECT_TRUE(outside_save->happened());
    EXPECT_EQ(by_tool.status, Status::Saved);
    EXPECT_EQ(by_page.status, Status::Conflict);
    EXPECT_EQ(read(), "旧内容工具改的");
}
#endif
