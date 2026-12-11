#pragma once

// 从零新建一份 PPT:母版、九个版式(编辑器里排成三行三列)、主题色和字体都在程序里现拼,不带模板文件(docs/slides.md)。

#include <string>
#include <string_view>
#include <vector>

namespace acecode::slides {

struct DeckTheme {
    std::string id;       // 给模型和接口用的名字
    std::string name;     // 写进文件的主题名
    bool dark = false;    // 深色底:浅色字
    bool bold_cover = false; // 封面和节标题用整页深色底
    // 主题色,RRGGBB。文字 / 背景按深浅各两个,再加六个强调色和两个链接色。
    std::string dark1, light1, dark2, light2;
    std::string accents[6];
    std::string link, visited_link;
    std::string heading_latin, heading_east_asian;
    std::string body_latin, body_east_asian;
};

const std::vector<DeckTheme>& deck_themes();
const DeckTheme* find_deck_theme(std::string_view id);

// 主题部件里的配色和字体两段;换主题时只换这两段。
std::string color_scheme_xml(const DeckTheme& theme, const std::string& prefix);
std::string font_scheme_xml(const DeckTheme& theme, const std::string& prefix);

// 新表格用的样式:表头强调色、隔行浅底。定义写进文件里,不靠软件自带的。
inline constexpr const char* kDefaultTableStyle = "{5C22544A-7EE6-4342-B048-85BDC9FD1C3A}";
std::string default_table_style_xml();
std::string table_styles_part();

// 一份可以直接落盘的 .pptx,里面有一页空的标题页。
std::string new_deck(const DeckTheme& theme);

} // namespace acecode::slides
