#pragma once

// 本机字体:给网页里的幻灯片引擎排版用(docs/slides.md)。
//
// 引擎排版只需要字宽、字符映射和字形替换表,不需要字形轮廓。一份中文字体 15–20 MB,
// 去掉轮廓只剩 0.2 MB 左右,排版结果逐字节相同(2026-12-10 在 48 页上比过)。
// 画字由浏览器直接用系统里装好的那份字体。

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace acecode::slides {

struct FontFaceRequest {
    std::string family;
    bool bold = false;
    bool italic = false;
};

struct FontFaceInfo {
    std::string full_name;        // 浏览器 local() 用
    std::string postscript_name;
    bool installed = true;        // false:Office 下载的云字体,系统里没装,浏览器按名字找不到
    std::filesystem::path file;
    int face_index = 0;           // .ttc 合集里的第几个
};

// 按家族名(任一语言,不分大小写)加粗斜体找。首次调用扫描字体目录,之后走缓存。
std::optional<FontFaceInfo> find_system_font(const FontFaceRequest& request);

// 完整的单个字体文件;.ttc 会拆成独立的一份。
std::optional<std::string> read_font_file(const FontFaceInfo& face);
// 只留排版要用的表。
std::optional<std::string> read_font_metrics(const FontFaceInfo& face);

// 以下两个只处理字节,单测直接用。
std::optional<std::string> extract_font_face(const std::string& bytes, int face_index, bool metrics_only);
struct ParsedFontNames {
    std::vector<std::string> families;
    std::string full_name;
    std::string postscript_name;
    bool bold = false;
    bool italic = false;
};
std::optional<ParsedFontNames> parse_font_names(const std::string& bytes);

} // namespace acecode::slides
