#include <gtest/gtest.h>

#include "utils/encoding.hpp"
#include "utils/utf8_path.hpp"

#include <filesystem>
#include <fstream>
#include <random>
#include <string_view>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <cstdlib>
#endif

namespace fs = std::filesystem;

namespace {

void append_utf16le(std::string& out, char16_t ch) {
    out.push_back(static_cast<char>(ch & 0xFF));
    out.push_back(static_cast<char>((ch >> 8) & 0xFF));
}

struct TempTree {
    fs::path path;
    TempTree() {
        path = fs::temp_directory_path() /
               ("acecode_utf8_path_test_" + std::to_string(std::random_device{}()));
        fs::create_directories(path);
    }
    ~TempTree() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

} // namespace

TEST(Utf8PathTest, RoundTripsNonAsciiPathThroughFilesystemBoundary) {
    TempTree tmp;
    const std::string leaf = u8"中文目录";
    fs::path dir = tmp.path / acecode::path_from_utf8(leaf);
    fs::create_directories(dir);

    std::string text = acecode::path_to_utf8(dir.filename());
    EXPECT_EQ(text, leaf);
    EXPECT_TRUE(acecode::is_valid_utf8(text));

    std::string generic = acecode::path_to_utf8_generic(dir);
    EXPECT_NE(generic.find(leaf), std::string::npos);
    EXPECT_TRUE(acecode::is_valid_utf8(generic));
}

TEST(Utf8PathTest, CurrentPathIsUtf8) {
    std::string cwd = acecode::current_path_utf8();
    EXPECT_FALSE(cwd.empty());
    EXPECT_TRUE(acecode::is_valid_utf8(cwd));
}

TEST(Utf8PathTest, EnvironmentValuesAreUtf8Internally) {
    constexpr const char* kName = "ACECODE_UTF8_ENV_TEST";
    const std::string value = u8"值-中文";

#ifdef _WIN32
    SetEnvironmentVariableW(acecode::utf8_to_wide(kName).c_str(),
                            acecode::utf8_to_wide(value).c_str());
#else
    setenv(kName, value.c_str(), 1);
#endif

    EXPECT_EQ(acecode::getenv_utf8(kName), value);
    EXPECT_TRUE(acecode::is_valid_utf8(acecode::getenv_utf8(kName)));

#ifdef _WIN32
    SetEnvironmentVariableW(acecode::utf8_to_wide(kName).c_str(), nullptr);
#else
    unsetenv(kName);
#endif
}

TEST(EncodingTest, EnsureUtf8ConvertsUtf16LeBomText) {
    std::string bytes;
    bytes.push_back(static_cast<char>(0xFF));
    bytes.push_back(static_cast<char>(0xFE));
    for (char16_t ch : std::u16string_view(u"name: 中文\n")) {
        append_utf16le(bytes, ch);
    }

    EXPECT_EQ(acecode::ensure_utf8(bytes), u8"name: 中文\n");
    EXPECT_TRUE(acecode::is_valid_utf8(acecode::ensure_utf8(bytes)));
}

// 场景:数据目录迁移要复制 / 删除超过 MAX_PATH(260)的深层文件,IO 前把绝对路径转成
// Windows 扩展长度形式。
// 期望:盘符路径先 lexically_normal(统一分隔符、消掉 `..`)再加 `\\?\`;UNC 路径转成
// `\\?\UNC\srv\share\...`;已带扩展 / 设备前缀的原样返回(不能重复加前缀);相对路径原样返回。
// bug 表现:修复前迁移遇到 >260 字符的文件报「cannot copy …: 系统找不到指定的路径」,
// 迁移必然失败。先规范化是必要的:`\\?\` 会跳过 Win32 规范化,`..` 与 `/` 不再被解析。
TEST(Utf8PathTest, ExtendedLengthPathPrefixesAbsoluteWindowsPaths) {
#ifdef _WIN32
    EXPECT_EQ(acecode::to_extended_length_path(fs::path(L"C:/a/b/../c")).native(),
              std::wstring(L"\\\\?\\C:\\a\\c"));
    EXPECT_EQ(acecode::to_extended_length_path(fs::path(L"\\\\srv\\share\\x")).native(),
              std::wstring(L"\\\\?\\UNC\\srv\\share\\x"));
    const fs::path already(L"\\\\?\\C:\\already\\x");
    EXPECT_EQ(acecode::to_extended_length_path(already).native(), already.native());
    const fs::path device(L"\\\\.\\pipe\\name");
    EXPECT_EQ(acecode::to_extended_length_path(device).native(), device.native());
    const fs::path relative(L"relative\\dir");
    EXPECT_EQ(acecode::to_extended_length_path(relative).native(), relative.native());
#else
    GTEST_SKIP() << "extended-length paths are Windows-only";
#endif
}

// 场景:POSIX 没有 `\\?\` 语法,也不需要绕 MAX_PATH。
// 期望:to_extended_length_path 是恒等函数,绝对 / 相对路径都原样返回(不做规范化)。
TEST(Utf8PathTest, ExtendedLengthPathIsIdentityOnPosix) {
#ifdef _WIN32
    GTEST_SKIP() << "POSIX-only identity check";
#else
    EXPECT_EQ(acecode::to_extended_length_path(fs::path("/a/b/../c")), fs::path("/a/b/../c"));
    EXPECT_EQ(acecode::to_extended_length_path(fs::path("rel/x")), fs::path("rel/x"));
#endif
}

// 场景:文件树、预览、编辑器读写深层目录里的文件(用户反馈很深的文件夹在文件列表里展不开)。
// 期望:只有长到普通形态放不下(>= 248 个 UTF-16 单元)的绝对路径才加 `\\?\` 前缀;短路径一个字符
// 都不改,包括名字末尾的点(普通形态下 Win32 会把它去掉,加了前缀就不去了,行为会变);
// 长的相对路径没法加前缀,原样返回。
TEST(Utf8PathTest, LongPathForIoOnlyPrefixesLongAbsolutePaths) {
#ifdef _WIN32
    const fs::path short_path(L"C:/repo/./src/name.");
    EXPECT_EQ(acecode::long_path_for_io(short_path).native(), short_path.native());

    std::wstring long_text = L"C:\\repo";
    while (long_text.size() < acecode::kWindowsShortPathLimit) long_text += L"\\segment";
    const fs::path long_path(long_text);
    EXPECT_EQ(acecode::long_path_for_io(long_path).native(), L"\\\\?\\" + long_text);

    const fs::path almost(std::wstring(L"C:\\") + std::wstring(acecode::kWindowsShortPathLimit - 4, L'a'));
    ASSERT_EQ(almost.native().size(), acecode::kWindowsShortPathLimit - 1);
    EXPECT_EQ(acecode::long_path_for_io(almost).native(), almost.native());

    const fs::path long_relative(std::wstring(acecode::kWindowsShortPathLimit + 10, L'r'));
    EXPECT_EQ(acecode::long_path_for_io(long_relative).native(), long_relative.native());
#else
    const fs::path deep("/" + std::string(400, 'a') + "/x");
    EXPECT_EQ(acecode::long_path_for_io(deep), deep);
#endif
}
