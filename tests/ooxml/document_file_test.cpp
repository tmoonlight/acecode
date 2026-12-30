// 覆盖 Office 文件怎样读、怎样整份替换(src/adapters/ooxml/document_file.cpp)。
// 一旦回归:页面每两秒查一次版本号,碰上存盘就偶尔回 500 io error;或者查版本号时占着文件,存盘要等上几十毫秒甚至报「被占用」。
#include "ooxml/document_file.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

#include <fstream>
#include <random>
#ifdef _WIN32
#include <windows.h>
#endif

using namespace acecode;

namespace {

class DocumentFile : public testing::Test {
protected:
    void SetUp() override {
        std::filesystem::create_directories(root);
        std::ofstream(file, std::ios::binary) << before;
    }
    void TearDown() override {
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    }
    std::filesystem::path root = std::filesystem::temp_directory_path() / ("ace-document-file-" + std::to_string(std::random_device{}()));
    std::filesystem::path file = root / path_from_utf8("预算.xlsx");
    std::string before = std::string(200 * 1024, 'a') + "旧"; // 比一次读的 64 KB 长
    std::string after = "新";
};

} // namespace

#ifdef _WIN32
// 场景:存盘正在进行,ReplaceFileW 以删除权限占着旧文件(每次约 5 毫秒)。这里照它的方式打开并一直占着,不靠撞时机。
// 期望:内容和版本号照样读得到。
// 回归表现:用 std::ifstream 打开时系统报 32(共享冲突),连着存盘时查版本号的 5 次尝试可能全部撞上,接口回 500。
TEST_F(DocumentFile, ReadableWhileAReplacementHoldsIt) {
    const HANDLE replacing = ::CreateFileW(file.c_str(), GENERIC_READ | DELETE | SYNCHRONIZE,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    ASSERT_NE(replacing, INVALID_HANDLE_VALUE);
    EXPECT_FALSE(std::ifstream(file, std::ios::binary)); // 前提:换成普通打开方式确实会失败
    EXPECT_EQ(ooxml::read_document_bytes(file), before);
    EXPECT_EQ(ooxml::hash_document_bytes(file), sha256_hex(before));
    ::CloseHandle(replacing);
}
#endif

// 场景:页面读到一半时存盘。期望:第一次替换就成功,不用等读的一方放开;读的一方接着读到的仍是完整的旧内容,再打开就是新内容。
// 回归表现:读的一方不允许改名时,替换要每 25 毫秒重试一次,占得久就报「file is in use」。
TEST_F(DocumentFile, AnOpenReaderDoesNotHoldUpSaving) {
    auto reader = ooxml::open_document_file(file);
    ASSERT_TRUE(reader);
    std::string seen(100, '\0');
    ASSERT_EQ(std::fread(seen.data(), 1, seen.size(), reader.get()), seen.size());
    int attempts = 0;
    const auto error = ooxml::write_document_file(path_to_utf8(file), after, ooxml::DocumentFileMode::Replace,
                                                  [&attempts] { return ++attempts > 0; });
    EXPECT_FALSE(error) << error.message();
    EXPECT_EQ(attempts, 1);
    std::string rest(before.size(), '\0');
    rest.resize(std::fread(rest.data(), 1, rest.size(), reader.get()));
    EXPECT_TRUE(seen + rest == before);
    EXPECT_EQ(ooxml::read_document_bytes(file), after);
}

// 场景:文件不存在。期望:说读不了,而不是给一份空内容或空内容的版本号。
TEST_F(DocumentFile, AMissingFileIsNotAnEmptyOne) {
    EXPECT_FALSE(ooxml::open_document_file(root / "gone.xlsx"));
    EXPECT_FALSE(ooxml::read_document_bytes(root / "gone.xlsx"));
    EXPECT_FALSE(ooxml::hash_document_bytes(root / "gone.xlsx"));
}
