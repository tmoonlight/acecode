#pragma once

// 各条修改指令共用的东西:读参数、找对象、写回一页。只给 deck_edit.cpp 和 edit_*.cpp 用。
//
// 参数不对或做不了时抛 EditError,由 apply_deck_edits 统一接住;调用方随后丢弃整个包。

#include "deck_edit.hpp"
#include "deck_model.hpp"
#include "deck_text.hpp"

#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace acecode::slides::edit {

using nlohmann::json;

struct EditError {
    std::string message;
};
[[noreturn]] void fail(std::string message);

constexpr double kEmuPerPoint = 12700;

// ---- 参数 ----
bool present(const json& edit, const char* name);
std::string text_param(const json& edit, const char* name);
std::string optional_text(const json& edit, const char* name);
double number_param(const json& edit, const char* name);
double number_or(const json& edit, const char* name, double fallback);
int whole_param(const json& edit, const char* name);
std::optional<bool> flag_param(const json& edit, const char* name);
std::string color_param(const json& edit, const char* name);      // RRGGBB
std::vector<std::string> texts_param(const json& edit, const char* name); // 没给返回空表;数字也收
std::size_t slide_param(const json& edit, const PptxPackage& package, const char* name = "slide"); // 从 0 数

// ---- 找对象、写回 ----
double emu(double pixels);
std::string whole_text(double value);

struct Target {
    SlideModel slide;
    const ShapeInfo* shape = nullptr; // 指向 slide.shapes
    std::string where;                // "slide 2 shape 5",写进结果和错误
};
SlideModel open_slide(const PptxPackage& package, std::size_t index);
Target find_target(const json& edit, const PptxPackage& package);
std::vector<const ShapeInfo*> find_shapes(const json& edit, const SlideModel& slide, std::size_t index); // shapes 或 shape
void write_slide(PptxPackage& package, const SlideModel& slide, std::vector<XmlEdit> edits);
void write_node(PptxPackage& package, const SlideModel& slide, int node, std::string xml);
// 兼容写法里同一个对象有两份内容,只改一份会不一致。
void require_plain(const Target& target);
void require_top_level(const Target& target, const char* instead);
// 严格版文件的命名空间不同,不支持加新内容。
void require_transitional(const PptxPackage& package);
// 去掉这一页不再提到的关系,以及因此走不到的部件。before 是修改之前走得到的部件。
void drop_unused_parts(PptxPackage& package, const SlideModel& before_slide, const std::set<std::string>& before);

int next_shape_id(const SlideModel& slide);
// 把一个完整的形状元素放到最上层。自带命名空间声明,不管这一页用的是什么前缀。
void append_shape(PptxPackage& package, const SlideModel& slide, std::string xml);
std::string transform_xml(const std::string& prefix, const ShapeRect& rect);
ShapeRect rect_param(const json& edit); // x y width height,都必须给,宽高大于 0
// 形状属性里某个子元素的先后顺序。
const std::vector<std::string_view>& shape_property_order();

const std::vector<std::string>& geometry_names(); // add_shape 认识的形状

// ---- 指令 ----
using Done = std::string; // 做了什么,一句英文

Done set_text(PptxPackage& package, const json& edit, DeckEditResult& result);
Done replace_text(PptxPackage& package, const json& edit);
Done format(PptxPackage& package, const json& edit, DeckEditResult& result);
Done set_position(PptxPackage& package, const json& edit);
Done add_shape(PptxPackage& package, const json& edit, DeckEditResult& result);
Done delete_shape(PptxPackage& package, const json& edit);
Done copy_shapes(PptxPackage& package, const json& edit, const DeckEditOptions& options, DeckEditResult& result);
Done group_shapes(PptxPackage& package, const json& edit, DeckEditResult& result);
Done ungroup_shape(PptxPackage& package, const json& edit, DeckEditResult& result);
Done add_picture(PptxPackage& package, const json& edit, const DeckEditOptions& options, DeckEditResult& result);
Done crop_picture(PptxPackage& package, const json& edit);
Done add_table(PptxPackage& package, const json& edit, DeckEditResult& result);
Done change_table(PptxPackage& package, const std::string& action, const json& edit);
Done add_chart(PptxPackage& package, const json& edit, DeckEditResult& result);
Done set_chart_data(PptxPackage& package, const json& edit);
Done set_theme(PptxPackage& package, const json& edit);
Done set_background(PptxPackage& package, const json& edit);
Done set_layout(PptxPackage& package, const json& edit);

// 给 format 和 add_shape 共用。
TextFormat text_format(const json& edit);
bool has_shape_style(const json& edit);
void format_text(PptxPackage& package, const json& edit, const TextFormat& style);
void format_shape(PptxPackage& package, const json& edit);

} // namespace acecode::slides::edit
