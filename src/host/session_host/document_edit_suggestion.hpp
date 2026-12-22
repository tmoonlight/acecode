#pragma once

#include "session_host/edit_suggestion.hpp"

namespace acecode {

// Word 段落或 Excel 单元格交给模型时的说明和内容。指令的写法与网页的 documentAi.js 要一起改。
std::vector<ChatMessage> word_edit_messages(const nlohmann::json& input);
std::vector<ChatMessage> sheet_edit_messages(const nlohmann::json& input);

} // namespace acecode
