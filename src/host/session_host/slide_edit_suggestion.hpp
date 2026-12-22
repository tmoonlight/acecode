#pragma once

// 幻灯片编辑器里的「让 AI 改」:把当前页和要求交给模型,模型只回一段修改指令(JSON)。
//
// 这里不碰文件:指令由网页里的引擎变成待确认的修改,用户点「保留」才写盘(docs/slides.md)。

#include "config/config.hpp"
#include "llm/llm_provider.hpp"

#include <nlohmann/json.hpp>

#include <memory>
#include <string>
#include <vector>

namespace acecode {

struct SlideEditSuggestion {
    std::string text;   // 模型的原始回复,由网页解析
    std::string error;  // 非空表示失败,给用户看
};

std::vector<ChatMessage> slide_edit_messages(const nlohmann::json& input);

// 没有会话时用的默认模型;config 要先合并账号模型。一个模型都没有时返回空。
std::shared_ptr<LlmProvider> default_slide_edit_provider(const AppConfig& config);

// 同步调用,最长三分钟。有会话时 provider 就是会话正在用的那个,不要再按名字去查模型:
// 查不到时换成别的模型,会扣到用户没选的账户上。
SlideEditSuggestion suggest_slide_edit(std::shared_ptr<LlmProvider> provider, const nlohmann::json& input);

} // namespace acecode
