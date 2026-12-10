// 覆盖 src/adapters/slides/system_fonts:给网页引擎的字体只带排版要用的表。
#include "slides/system_fonts.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <utility>
#include <vector>

using namespace acecode::slides;

namespace {

void put16(std::string& out, std::uint32_t v) {
    out += static_cast<char>((v >> 8) & 0xFF);
    out += static_cast<char>(v & 0xFF);
}
void put32(std::string& out, std::uint32_t v) {
    put16(out, v >> 16);
    put16(out, v & 0xFFFF);
}
std::uint32_t be32(const std::string& b, std::size_t at) {
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < 4; ++i) v = (v << 8) | static_cast<unsigned char>(b[at + i]);
    return v;
}

using Tables = std::vector<std::pair<std::string, std::string>>;

// 拼一份最小的字体文件;base 是它在合集里的起点。
std::string font(const Tables& tables, std::size_t base = 0) {
    std::string out;
    put32(out, 0x00010000);
    put16(out, static_cast<std::uint32_t>(tables.size()));
    out += std::string(6, '\0');
    std::size_t at = base + 12 + tables.size() * 16;
    for (const auto& [tag, data] : tables) {
        out += tag;
        put32(out, 7);
        put32(out, static_cast<std::uint32_t>(at));
        put32(out, static_cast<std::uint32_t>(data.size()));
        at += data.size();
    }
    for (const auto& item : tables) out += item.second;
    return out;
}

std::string utf16(const std::u16string& text) {
    std::string out;
    for (const char16_t c : text) put16(out, c);
    return out;
}

std::string name_table(const std::vector<std::tuple<int, int, std::u16string>>& names) {
    std::string records;
    std::string strings;
    for (const auto& [language, id, text] : names) {
        const auto raw = utf16(text);
        put16(records, 3);
        put16(records, 1);
        put16(records, static_cast<std::uint32_t>(language));
        put16(records, static_cast<std::uint32_t>(id));
        put16(records, static_cast<std::uint32_t>(raw.size()));
        put16(records, static_cast<std::uint32_t>(strings.size()));
        strings += raw;
    }
    std::string out;
    put16(out, 0);
    put16(out, static_cast<std::uint32_t>(names.size()));
    put16(out, static_cast<std::uint32_t>(6 + records.size()));
    return out + records + strings;
}

} // namespace

// 场景:一份带轮廓(glyf / loca)和字宽(hmtx / cmap)的字体。
// 期望:排版用的那份没有轮廓表,其余表内容不变,文件小得多。
TEST(SlidesSystemFonts, MetricsCopyLeavesOutTheOutlines) {
    const auto full = font({{"cmap", "CMAP"}, {"glyf", std::string(4000, 'G')}, {"hmtx", "HMTX!"}, {"loca", "LOCA"}});
    const auto small = extract_font_face(full, 0, true);
    ASSERT_TRUE(small);
    EXPECT_LT(small->size(), 100u);
    EXPECT_EQ(small->find("glyf"), std::string::npos);
    EXPECT_EQ(small->find("loca"), std::string::npos);
    const auto hmtx = small->find("hmtx");
    ASSERT_NE(hmtx, std::string::npos);
    EXPECT_EQ(small->substr(be32(*small, hmtx + 8), be32(*small, hmtx + 12)), "HMTX!");
    EXPECT_EQ(extract_font_face(full, 0, false), full); // 要完整文件时原样给
}

// 场景:微软雅黑这类 .ttc 合集,一个文件里放着几个字体;引擎不认合集。
// 期望:按序号拆成独立的一份;序号越界返回空。
TEST(SlidesSystemFonts, TakesOneFaceOutOfACollection) {
    std::string collection = "ttcf";
    put32(collection, 0x00010000);
    put32(collection, 2);
    const std::size_t first = 20;
    const auto a = font({{"hmtx", "AAAA"}}, first);
    put32(collection, static_cast<std::uint32_t>(first));
    put32(collection, static_cast<std::uint32_t>(first + a.size()));
    collection += a + font({{"hmtx", "BBBB"}}, first + a.size());
    const auto second = extract_font_face(collection, 1, false);
    ASSERT_TRUE(second);
    EXPECT_EQ(second->substr(0, 4), std::string("\0\1\0\0", 4));
    EXPECT_NE(second->find("BBBB"), std::string::npos);
    EXPECT_EQ(second->find("AAAA"), std::string::npos);
    EXPECT_FALSE(extract_font_face(collection, 2, false));
}

// 场景:表的位置指到文件外面(坏字体或恶意字体)。期望:拒绝,不越界读。
TEST(SlidesSystemFonts, RejectsTablesOutsideTheFile) {
    auto broken = font({{"hmtx", "HMTX"}});
    broken.resize(broken.size() - 2);
    EXPECT_FALSE(extract_font_face(broken, 0, true));
    EXPECT_FALSE(extract_font_face("short", 0, true));
}

// 场景:字体同时有英文名和中文名,PPT 里两种写法都会出现。
// 期望:两个家族名都能查到;浏览器用的全名取英文那个;粗体标志读对。
TEST(SlidesSystemFonts, ReadsNamesInEveryLanguage) {
    std::string os2(64, '\0');
    os2[63] = 0x20;
    const auto parsed = parse_font_names(font({{"OS/2", os2}, {"name", name_table({
        {0x804, 1, u"微软雅黑"}, {0x804, 4, u"微软雅黑 Bold"}, {0x409, 1, u"Microsoft YaHei"},
        {0x409, 4, u"Microsoft YaHei Bold"}, {0x409, 6, u"MicrosoftYaHei-Bold"}})}}));
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->families, (std::vector<std::string>{"Microsoft YaHei", "微软雅黑"}));
    EXPECT_EQ(parsed->full_name, "Microsoft YaHei Bold");
    EXPECT_EQ(parsed->postscript_name, "MicrosoftYaHei-Bold");
    EXPECT_TRUE(parsed->bold);
    EXPECT_FALSE(parsed->italic);
}
