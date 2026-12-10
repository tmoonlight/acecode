#pragma once

// 在包里增删部件时要一起维护的东西:部件名、内容类型、关系表。

#include "pptx_package.hpp"

#include <map>
#include <set>
#include <string>
#include <string_view>

namespace acecode::slides {

// 同一目录下同名编号里第一个没用过的:ppt/slides/slide3.xml → ppt/slides/slide7.xml。
std::string next_part_name(const PptxPackage& package, const std::string& part);

// 内容类型:照抄 from 的登记 / 按部件名登记 / 按扩展名登记(已有就不重复加)。
void copy_content_type(PptxPackage& package, const std::string& from, const std::string& to);
void add_content_type(PptxPackage& package, const std::string& part, std::string_view type);
void add_extension_type(PptxPackage& package, std::string_view extension, std::string_view type);

// 加一条内部关系,返回它的编号。type 是完整网址。
// external 时 target 原样写(网址等)。
std::string add_relationship(PptxPackage& package, const std::string& part, std::string_view type, const std::string& target,
                             bool external = false);
void remove_relationships(PptxPackage& package, const std::string& part, const std::set<std::string>& ids);
// 编号 → 新目标。
void retarget_relationships(PptxPackage& package, const std::string& part, const std::map<std::string, std::string>& targets);

// 复制一个部件(连同它引用的部件)并登记内容类型,返回新部件名。
std::string clone_part(PptxPackage& package, const std::string& part);
// 从另一份文件里搬过来,规则同上;reuse 时目标里已有同名同内容的就直接用它(图片)。搬不了(牵着别的页面)返回空串。
std::string import_part(const PptxPackage& source, const std::string& part, PptxPackage& package, bool reuse);

// 从包根沿关系走得到的全部部件。
std::set<std::string> reachable_parts(const PptxPackage& package);
// 删掉一个部件:内容、关系表、内容类型登记。
void remove_part(PptxPackage& package, const std::string& part);

} // namespace acecode::slides
