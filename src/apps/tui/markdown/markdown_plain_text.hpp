#pragma once

#include <string>

namespace acecode::markdown {

// 助手回复 → 系统通知用的单行纯文字(与网页端 web/src/lib/markdownPlainText.js 的
// markdownToPlainText 同一规则):去掉格式符号,跳过代码块和表格;整条回复只有代码或
// 表格时退回显示其中的文字,不返回空串。必须先转换再截断,先截断会留下半个 `**`。
std::string markdown_to_plain_text(const std::string& markdown);

} // namespace acecode::markdown
