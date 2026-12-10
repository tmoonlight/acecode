#pragma once

// 图表部件和它内嵌的 Excel。图表里显示的数字存了两份:图表 XML 里的缓存和内嵌工作簿,
// 两份必须一起写,否则在 PowerPoint 里点「编辑数据」就变回旧的。

#include "pptx_package.hpp"

#include <optional>
#include <string>
#include <vector>

namespace acecode::slides {

struct ChartSeries {
    std::string name;
    std::vector<std::optional<double>> values; // 空缺的点是 nullopt
};

struct ChartData {
    std::vector<std::string> categories;
    std::vector<ChartSeries> series;
};

// column / bar / line / pie / doughnut / area,柱形和条形、面积可以堆积。
bool is_chart_kind(const std::string& kind);
std::string new_chart_xml(const std::string& kind, bool stacked, const std::string& title, const ChartData& data);

// 第一列是分类,后面每列一个系列,第一行是系列名。
std::string chart_workbook(const ChartData& data);

// 读图表现在的数据。散点图、多级分类这些不支持的返回 nullopt,error 写原因。
std::optional<ChartData> read_chart_data(const std::string& chart_xml, std::string& error);
// 换成新数据,其余样式不动。系列增加时照最后一个系列的样子做新的。
std::optional<std::string> chart_with_data(const std::string& chart_xml, const ChartData& data, std::string& error);

// 内嵌工作簿里除了一张纯数字的表没有别的,整份换掉不会丢东西。
bool is_plain_workbook(const std::string& bytes);

} // namespace acecode::slides
