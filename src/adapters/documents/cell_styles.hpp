#pragma once

// 单元格格式表(xl/styles.xml):查数字格式,按需要追加新的组合(docs/documents.md)。
//
// 只往后追加,已有的格式一条都不改,所以别的单元格不受影响。

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace acecode::documents {

struct CellFormat {
    std::optional<bool> bold;
    std::optional<bool> italic;
    std::optional<bool> underline;
    std::optional<bool> strike;
    std::optional<double> size;               // 磅
    std::optional<std::string> color;         // RRGGBB
    std::optional<std::string> fill;          // RRGGBB,空串是去掉底色
    std::optional<std::string> font;
    std::optional<std::string> align;         // left / center / right / general
    std::optional<bool> wrap;
    std::optional<std::string> number_format; // 格式代码
    bool changes_font() const { return bold || italic || underline || strike || size || color || font; }
    bool empty() const { return !changes_font() && !fill && !align && !wrap && !number_format; }
    std::string key() const;                  // 相同的修改得到相同的字
};

class StyleBook {
public:
    // xml 是 styles.xml 的原文;文件里没有这个部件时传空串,会从一份最简单的开始。
    explicit StyleBook(std::string xml);

    const std::string& number_format(int style) const;   // 没设置是 "General"
    bool locked(int style) const;                        // 工作表受保护时这一格能不能改
    // 在 style 的基础上改几样之后的格式编号;需要时追加。格式表读不了时返回 nullopt。
    std::optional<int> with_format(int style, const CellFormat& change);

    bool changed() const { return changed_; }
    const std::string& text() const { return xml_; }
    int count() const { return static_cast<int>(formats_.size()); }

private:
    struct Format {
        std::string code;
        bool locked = true;
    };
    void index();
    int append(std::string_view list, std::string_view item, const std::string& element);
    int number_format_id(const std::string& code);

    std::string xml_;
    bool changed_ = false;
    std::vector<Format> formats_;
    std::map<std::pair<int, std::string>, int> made_;
};

// 能不能写进文件:引号要成对,认不得的字母要放进引号,否则 Excel 会说文件损坏。
// 成功时 code 可能被补上引号;失败返回原因。
std::string number_format_problem(std::string& code);

} // namespace acecode::documents
