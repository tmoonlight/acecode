#pragma once

// 「让 AI 改」:把选中的内容和要求交给模型,模型只回一段修改指令(JSON)。幻灯片、Word 和 Excel 共用。
//
// 这里不碰文件:指令由网页解析,幻灯片等用户点「保留」,Word 和 Excel 当成一次可以撤销的修改(docs/slides.md、docs/documents.md)。

#include "config/config.hpp"
#include "llm/llm_provider.hpp"

#include <nlohmann/json.hpp>

#include <memory>
#include <string>
#include <vector>

namespace acecode {

struct EditSuggestion {
    std::string text;   // 模型的原始回复,由网页解析
    std::string error;  // 非空表示失败,给用户看
};

// 没有会话时用的默认模型;config 要先合并账号模型。一个模型都没有时返回空。
std::shared_ptr<LlmProvider> default_edit_provider(const AppConfig& config);

// 同步调用,最长三分钟。有会话时 provider 就是会话正在用的那个,不要再按名字去查模型:
// 查不到时换成别的模型,会扣到用户没选的账户上。
EditSuggestion suggest_edit(std::shared_ptr<LlmProvider> provider, std::vector<ChatMessage> messages);

// instructions 是给模型的说明,input 是选中的内容和要求。
std::vector<ChatMessage> edit_messages(const char* instructions, const nlohmann::json& input);

} // namespace acecode
