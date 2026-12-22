#pragma once

#include "session_host/edit_suggestion.hpp"

namespace acecode {

// 幻灯片的一页交给模型时的说明和内容。指令的写法与网页的 aiEdit.js 要一起改。
std::vector<ChatMessage> slide_edit_messages(const nlohmann::json& input);

} // namespace acecode
