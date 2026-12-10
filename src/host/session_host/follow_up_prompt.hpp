#pragma once

#include "config/config.hpp"
#include "llm/llm_provider.hpp"

#include <atomic>
#include <memory>
#include <optional>

namespace acecode {

struct FollowUpContext {
    std::string completion_key;
    nlohmann::json messages = nlohmann::json::array();
    // 最后一条用户消息来自消息通道(QQ / 微信等):回复发回那边,网页输入框用不上预测。
    bool channel_input = false;
};

// Reads at most 2 MiB of the persisted tail. No reasoning, tool arguments or
// system instructions enter the bounded model context.
std::optional<FollowUpContext> read_follow_up_context(const std::string& path);
std::vector<ChatMessage> follow_up_messages(const FollowUpContext& context,
                                          const std::string& locale);
std::optional<std::string> parse_follow_up_prompt(const std::string& content);
std::optional<std::string> generate_follow_up_prompt(
    LlmProvider& provider, const FollowUpContext& context, const std::string& locale,
    const std::atomic<bool>* cancelled = nullptr);
// `stop` 置位时尽快放弃(进程退出),不再等满 15 秒的模型预算。
std::optional<std::string> generate_session_follow_up_prompt(
    const AppConfig& config, const std::string& session_model_name,
    const FollowUpContext& context,
    std::shared_ptr<const std::atomic<bool>> stop = {});

} // namespace acecode
