#pragma once

// Excel 怎样看待一个值:文字当不当数字、两个值相不相等、怎样取整、条件怎样匹配(docs/documents.md)。
//
// 都用真 Excel 核对过。没核对过的、与语言地区有关的一律抛 Unsupported,不猜。

#include "cell_value.hpp"

#include <string>
#include <vector>

namespace acecode::documents::calc {

struct Unsupported {};                     // 算不了
struct ExcelError { std::string code; };   // 结果是错误值,如 #DIV/0!

double as_number(const CellValue& value);
bool as_truth(const CellValue& value);
std::string as_text(const CellValue& value);

// 只留 15 位有效数字。比较和取整之前都先这样做一遍:0.1+0.2 等于 0.3。
double fifteen_digits(double value);
// 加出来几乎是零就当零。只用在公式最后一步的加减,以及 SUM 加最后一个数。
double settled(double a, double b, double total);
// 超出范围是 #NUM!,小到存不下算零。
double checked(double value);

enum class Rounding { Nearest, Up, Down };
double round_decimal(double value, double digits, Rounding rounding);
double whole_part(double value);           // INT

bool same_text(const std::string& a, const std::string& b); // 不分大小写
int compare(const CellValue& a, const CellValue& b, bool ordered); // ordered 是假时只看等不等

double date_number(double year, double month, double day);
struct DateParts {
    int year = 0;
    int month = 0;
    int day = 0;
};
DateParts date_parts(double serial);

// 带 * 和 ? 的文字,~ 后面的按原样。
class TextPattern {
public:
    explicit TextPattern(const std::string& text);
    bool matches(const std::string& text) const;
private:
    struct Piece {
        enum class Kind { Letter, One, Many } kind = Kind::Letter;
        char32_t letter = 0;
    };
    std::string text_;
    std::vector<Piece> pieces_;            // 没有通配符时是空的
};

// COUNTIF、SUMIF 的条件:5、">=5"、"<>abc"、"a*"。
class Criterion {
public:
    explicit Criterion(const CellValue& wanted);
    bool matches(const CellValue& cell) const;
private:
    enum class Test { Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual, Blank, BlankOrEmpty, NotBlank };
    Test test_ = Test::Equal;
    CellValue wanted_;
    TextPattern pattern_{""};
};

} // namespace acecode::documents::calc
