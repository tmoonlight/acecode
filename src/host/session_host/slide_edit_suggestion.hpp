#pragma once

// 幻灯片编辑器里的「让 AI 改」:把当前页和要求交给模型,模型只回一段修改指令(JSON)。
//
// 这里不碰文件:指令由网页里的引擎变成待确认的修改,用户点「保留」才写盘(docs/slides.md)。

#include "config/config.hpp"
#include "llm/llm_provider.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace acecode {

struct SlideEditSuggestion {
    std::string text;   // 模型的原始回复,由网页解析
    std::string error;  // 非空表示失败,给用户看
};

std::vector<ChatMessage> slide_edit_messages(const nlohmann::json& input);

// 同步调用,最长三分钟。model_name 为空或已不存在时用默认模型。
SlideEditSuggestion suggest_slide_edit(const AppConfig& config, const std::string& model_name,
                                       const nlohmann::json& input);

} // namespace acecode
