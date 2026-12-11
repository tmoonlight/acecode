#pragma once

// 存盘前的修补与检查(docs/slides.md)。
//
// 网页里的引擎存出的文件,有几种情况 PowerPoint 会拒绝打开(2026-12-10 用真 PowerPoint 逐种测出):
// 复制页面后两页共用同一份图表 / SmartArt 数据;删掉带动画的形状后动画还指着它。
// 页面保存和对话工具保存都先过 repair_for_powerpoint,再用 package_problems 核对没有新问题。

#include "pptx_package.hpp"

#include <set>
#include <string>
#include <vector>

namespace acecode::slides {

// 就地修补,返回是否改了东西。没有上面这些情况时一个字节都不动。
bool repair_for_powerpoint(PptxPackage& package);

// 去掉一页里这些对象的动画(组合之后成员不能单独有动画)。
void drop_animations(PptxPackage& package, const std::string& slide, const std::set<int>& shapes);

// 包里会让 PowerPoint 打不开或要求修复的问题,每条一句英文。
// 原文件可能本来就有几条(别的软件生成的),调用方只该拒绝「改完之后多出来的」。
std::vector<std::string> package_problems(const PptxPackage& package);

struct PreparedPackage {
    std::string bytes;                  // 可以落盘的内容;problems 非空时不要用
    std::string error;                  // 包本身读不了
    std::vector<std::string> problems;  // 比 baseline 多出来的问题
};

// 页面引擎写的文字不带语言(lang),PowerPoint 就不对它用中日韩的断行规则,逗号会排到行首。
// 有中日韩文字、却没标语言的那几截补上;baseline 不为空时只看与它不同的部件(没改过的部件原样)。改了返回 true。
bool tag_text_languages(PptxPackage& package, const PptxPackage* baseline);

// 把要保存的字节修补好并检查。baseline 是磁盘上现有的文件,用来排除原本就有的问题。
// tag_languages:编辑器存的,先对改过的部件 tag_text_languages(对话工具写字时自己标,不用)。
PreparedPackage prepare_for_save(std::string bytes, const std::string& baseline, bool tag_languages = false);

// 整份文件里用得最多的中文字体名;没有中文或没设置时返回主题的中文正文字体,都没有为空。
std::string main_east_asian_font(const PptxPackage& package);

} // namespace acecode::slides
