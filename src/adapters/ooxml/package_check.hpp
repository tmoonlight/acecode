#pragma once

// 存盘前的包结构检查,PPT / Word / Excel 共用:有一条 Office 就会打不开或要求修复。
//
// 每条问题一句英文,冒号前是种类。原文件可能本来就有几条(别的软件生成的),
// 调用方只该拒绝「改完之后多出来的」,用 added_problems 比。

#include "package.hpp"

#include <string>
#include <vector>

namespace acecode::ooxml {

// 一个已经解析好的部件:前缀都声明了,r:id 都在关系表里,关系指向的部件都在。
void check_part(const Package& package, const std::string& part, const XmlDocument& doc, std::vector<std::string>& problems);
// 同上,先读出来解析;解析不了也算一条问题。
void check_part(const Package& package, const std::string& part, std::vector<std::string>& problems);
// 内容类型表:没有重复,没有指向不存在的部件;all 时还要求每个部件都有类型。
void check_content_types(const Package& package, bool all, std::vector<std::string>& problems);

// now 里比 before 多出来的问题,按种类数条数(部件编号可能变了,不能逐条比)。
std::vector<std::string> added_problems(std::vector<std::string> now, const std::vector<std::string>& before);

} // namespace acecode::ooxml
