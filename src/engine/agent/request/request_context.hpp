#pragma once

#include "llm/llm_provider.hpp"
#include "prompt/system_prompt.hpp"
#include "session/todo_state.hpp"

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

namespace acecode { class SessionManager; struct CompactResult; class MtimeTracker; }

namespace acecode::agent::detail {

std::string build_plan_mode_context_prompt(SessionManager* session_manager,
                                           bool ask_user_allowed,
                                           bool exit_plan_mode_allowed, MtimeTracker& mtime);

void append_plan_mode_context_for_api(std::vector<ChatMessage>& messages,
                                      const std::string& context);

// 用户关掉「下一步」框时给模型的说明:task_complete 只给 summary。工具说明与系统提示不变,
// 关掉才多出这一节,开着的会话逐字节不变。
std::string build_next_step_box_off_context_prompt();
// 最近一条用户发言来自消息通道,而且那边把回复里的图转成静态图片(metadata.channel.figures == "image")。
bool latest_user_message_gets_still_figures(const std::vector<ChatMessage>& history);
// 上面成立时给模型的说明:IM 里看到的图是静态图片,图里的交互不可用。文本固定,逐字节稳定。
std::string build_channel_figures_context_prompt();

void append_todo_context_for_api(std::vector<ChatMessage>& messages,
                                 const std::vector<TodoItem>& todos);

void append_request_context_for_api(std::vector<ChatMessage>& messages,
                                    const std::string& context);

std::string cached_context_for_api(const PromptContextBlock& block,
                                   std::string& cached_key,
                                   std::string& cached_content);

} // namespace acecode::agent::detail
