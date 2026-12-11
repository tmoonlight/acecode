#pragma once

// 一页里有哪些对象:编号、种类、位置、文字。读给模型看,也是修改时按编号找对象的依据。
//
// 对象用「页码 + p:cNvPr 的 id」指定,与页面里「加入对话」写出来的相同
// (web/src/lib/slides/selectionContext.js)。位置的单位是像素,1 像素 = 9525 EMU。

#include "pptx_package.hpp"

#include <optional>
#include <string>
#include <vector>

namespace acecode::slides {

constexpr double kEmuPerPixel = 9525.0;

struct ShapeRect {
    double x = 0;
    double y = 0;
    double w = 0;
    double h = 0;
};

struct ShapeInfo {
    int node = -1;        // 形状元素
    int container = -1;   // 删除时要整个去掉的元素;多数等于 node,兼容写法里是外层的 AlternateContent
    int id = 0;
    std::string name;
    // text / shape / picture / table / chart / smartart / group / line / media / object
    std::string kind;
    std::string placeholder;         // 占位符类型:title / body …;不是占位符为空
    std::optional<ShapeRect> rect;   // EMU,页面坐标;占位符没写位置时取版式或母版的
    double rotation = 0;             // 度,顺时针
    bool flipped = false;
    int depth = 0;                   // 0 是页面上的,1 起是组合里的
    int parent = -1;                 // 所在组合在 shapes 里的下标
    // 自己写的坐标 → 页面坐标:页面 = origin + 自己 * scale。只有组合里的对象不是 0 / 1。
    double origin_x = 0, origin_y = 0, scale_x = 1, scale_y = 1;
    bool alternate = false;          // 写在 AlternateContent 里,有两份内容
    int text_body = -1;              // txBody 元素,没有为 -1
    int table = -1;                  // a:tbl 元素
};

struct SlideModel {
    std::string part;
    std::string layout_part;
    XmlDocument doc;
    std::vector<ShapeInfo> shapes;   // 按层叠顺序;组合后面紧跟它的成员

    const ShapeInfo* find(int id) const;
};

std::optional<SlideModel> load_slide(const PptxPackage& package, const std::string& part);

// 关系表里某类型的第一个内部目标(suffix 如 "/slideLayout"),没有为空。
std::string related_part(const PptxPackage& package, const std::string& part, std::string_view suffix);

struct LayoutInfo {
    std::string part;
    std::string name;
};
std::vector<LayoutInfo> layouts(const PptxPackage& package);

// 版式里各占位符的位置(EMU),编辑器画版式示意图用;日期、页脚、页码不算,版式里没写位置的取母版里同类的。
struct LayoutBox {
    std::string type;  // title / ctrTitle / body / pic …;没写类型的是 content
    ShapeRect rect;
};
struct LayoutPreview {
    std::string part;
    std::string name;
    std::vector<LayoutBox> boxes;
};
std::vector<LayoutPreview> layout_previews(const PptxPackage& package);

// 备注正文所在的 txBody;没有备注为空。
std::string notes_text(const PptxPackage& package, const std::string& slide_part);

// 对象自己的 xfrm 元素;没有(占位符沿用版式的位置)返回 -1。
int transform_node(const XmlDocument& doc, int shape);

// 表格里第几行第几列(从 1 数)的 a:tc,超出范围返回 -1。
int table_cell(const XmlDocument& doc, int table, int row, int column);

// 给模型看的说明。pages 是从 0 数的页码,空表示全部;写到 max_bytes 左右停下,并说明还有哪几页没写。
std::string describe_deck(const PptxPackage& package, const std::vector<std::size_t>& pages, std::size_t max_bytes);
std::string describe_slide(const PptxPackage& package, std::size_t index);

} // namespace acecode::slides
