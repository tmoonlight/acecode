#pragma once

// 单元格里的值:与 JSON、与人写的文字、与 Excel 的日期序号之间怎样换(docs/documents.md)。

#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace acecode::documents {

struct CellValue {
    enum class Kind { Blank, Number, Text, Bool, Error, Formula };
    // 单元格还是「常规」格式时要补上的数字格式。
    enum class Shape { Plain, Date, DateTime, Time, Percent, PercentCents, Thousands, ThousandsCents };
    Kind kind = Kind::Blank;
    Shape shape = Shape::Plain;
    double number = 0;      // Number;Bool 用 0 / 1
    std::string text;       // Text、Error;Formula 是公式原文,不带等号

    static CellValue of_number(double value, Shape shape = Shape::Plain);
    static CellValue of_text(std::string value);
    static CellValue of_bool(bool value);
    static CellValue of_error(std::string value);
    bool operator==(const CellValue& other) const;
};

// 能原样读回来的最短写法 / 与 Excel 一样只留 15 位有效数字的写法。
std::string exact_number(double value);
std::string shown_number(double value);

// 对话工具给的值:类型由 JSON 决定。文字里只有「=」开头的是公式,2026-12-22 这种完整写法是日期,
// 单引号开头的一律当文字(单引号本身不要)。
CellValue value_from_json(const nlohmann::json& value, bool date1904);
// 人在格子里打的字:照 Excel 的习惯认数字、百分比、日期、TRUE / FALSE、错误值和公式。
CellValue value_from_typing(std::string text, bool date1904);

// 序号写成 2026-12-22 / 2026-12-22 13:45 / 13:45:30。超出能表示的范围返回 nullopt。
std::optional<std::string> serial_text(double serial, bool date1904, const std::string& number_format);
// 公历日期与天数互换(1970-01-01 是 0)。
struct CivilDate {
    long long year;
    int month;
    int day;
};
long long days_from_civil(long long year, int month, int day);
CivilDate civil_from_days(long long days);
bool is_date_format(const std::string& number_format);

// 给模型看的一格:文字容易被看成别的类型时前面加单引号,有换行等特殊内容时写成带引号的 JSON 字符串。
std::string described_value(const CellValue& value, bool date1904, const std::string& number_format);

// 表格文件里不能直接写的字符用 _x000D_ 这种写法。
std::string decode_cell_text(const std::string& text);
std::string encode_cell_text(const std::string& text);

} // namespace acecode::documents
