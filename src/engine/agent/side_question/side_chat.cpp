#include "side_chat.hpp"

#include "agent/detail/agent_payloads.hpp"
#include "agent/turn/response_recovery.hpp"
#include "provider/retry_policy.hpp"
#include "provider/text_tool_call_recovery.hpp"
#include "tool/tool_executor.hpp"
#include "utils/encoding.hpp"
#include "utils/logger.hpp"
#include "utils/uuid.hpp"

#include <algorithm>
#include <cctype>

namespace acecode {
namespace {

std::string trim_side_text(const std::string& text) {
    const auto first = std::find_if_not(text.begin(), text.end(), [](unsigned char ch) {
        return std::isspace(ch) != 0;
    });
    const auto last = std::find_if_not(text.rbegin(), text.rend(), [](unsigned char ch) {
        return std::isspace(ch) != 0;
    }).base();
    return first < last ? std::string(first, last) : std::string{};
}

std::string join_names(const std::vector<std::string>& names) {
    std::string joined;
    for (const auto& name : names) {
        if (!joined.empty()) joined += ", ";
        joined += name;
    }
    return joined;
}

// 主会话的系统提示列着 bash / 写文件等全部工具,侧边对话只放出只读子集。不把
// 「哪些能用、其它都不能用」说死,模型会照着主会话历史去调 bash —— 没有工具表时
// 它就把调用写成尖括号正文,这正是这里要修的现象。
std::string side_chat_instruction(const std::vector<std::string>& read_tool_names,
                                  bool can_send_to_main) {
    std::string text =
        "The following messages are a separate, read-only side conversation "
        "about the main conversation above. Answer the latest side question "
        "using both contexts. Do not continue the main task or claim that you "
        "changed files or session state.";
    if (read_tool_names.empty() && !can_send_to_main) {
        return text + " Do not call tools. Answer directly.";
    }
    if (!read_tool_names.empty()) {
        text += " In this side conversation you may call only these read-only tools: " +
            join_names(read_tool_names) +
            ". Use them only when the answer needs information that is not "
            "already in the context.";
    }
    if (can_send_to_main) {
        // 侧边对话做不了的事(写文件、跑命令、继续任务)要主动交给主会话,而不是
        // 让用户自己再去主会话说一遍 —— 每条都要用户确认才送达,所以主动提议是安全的。
        // 主会话看不到侧边对话,发过去的话必须自成一体(对齐 Claude 侧边会话的
        // SendMessage to parent)。
        text += std::string(" Nothing you write here reaches the main session unless you call ") +
            kSideChatSendToMainTool +
            ". When the user wants something this side chat cannot do itself, such "
            "as creating or editing files, running commands, or continuing the task, "
            "do not tell them to ask the main session themselves: call it with a "
            "self-contained request so the main agent does it. Also call it when the "
            "user asks you to pass something to the main agent. The main agent cannot "
            "see this side conversation, so include every detail it needs. The user "
            "confirms each message before it is delivered, so proposing one is safe; "
            "after the result, tell the user briefly what happened. Do not use it for "
            "questions you can answer here.";
    }
    return text +
        " Every other tool mentioned above (shell commands, file edits, "
        "sub-agents and so on) is unavailable here. Call tools through the "
        "native tool-calling interface, never write tool calls as text, and "
        "finish with a direct answer.";
}

std::string text_tool_call_correction(const TextToolCallDiagnostic& diagnostic,
                                      const std::vector<std::string>& tool_names) {
    if (tool_names.empty()) {
        return "[SYSTEM NOTE] Your previous reply wrote a tool call as plain text. "
               "Tools are unavailable in this side conversation and nothing was "
               "executed. Answer the side question directly in plain text.";
    }
    return build_text_tool_call_correction_prompt(diagnostic, tool_names) +
        "\nOnly these tools exist in this side conversation: " +
        join_names(tool_names) +
        ". Shell commands and file edits are not available; use one of these "
        "tools or answer from the context you already have.";
}

// 空回复后的追问。不把那条空的 assistant 消息带上:部分服务会拒绝空消息。
std::string empty_reply_nudge(bool truncated_by_length) {
    return truncated_by_length
        ? "[SYSTEM NOTE] Your previous reply was cut off by the output token limit "
          "before any answer text was produced. Keep internal reasoning brief this "
          "time and answer the side question directly."
        : "[SYSTEM NOTE] Your previous reply was empty: it contained no answer text "
          "and no tool calls. Answer the side question now in plain text.";
}

SideChatRetryNotice provider_retry_notice(const ProviderErrorInfo& info, bool waiting) {
    SideChatRetryNotice notice;
    notice.reason = provider_error_is_rate_limited(info.status_code, info.raw_body)
        ? SideChatRetryNotice::Reason::RateLimited : SideChatRetryNotice::Reason::Unavailable;
    notice.waiting = waiting;
    notice.attempt = info.retry_attempt;
    notice.max_attempts = info.retry_max_attempts;
    notice.delay_ms = waiting ? info.retry_delay_ms : 0;
    return notice;
}

// 新一步的正文与上一步之间空一行,让各步拼成的回答在 Markdown 里分段。
std::string step_separator(const std::string& answer) {
    if (answer.empty()) return {};
    if (answer.size() >= 2 && answer.compare(answer.size() - 2, 2, "\n\n") == 0) return {};
    return answer.back() == '\n' ? "\n" : "\n\n";
}

// 界面上的工具行只显示一个简短参数(路径 / 搜索模式),不显示原始 JSON。
std::string side_chat_tool_target(const std::string& arguments_json) {
    try {
        const auto args = nlohmann::json::parse(arguments_json);
        if (!args.is_object()) return {};
        for (const char* key : {"file_path", "pattern", "query", "filePath", "path"}) {
            const auto it = args.find(key);
            if (it != args.end() && it->is_string() && !it->get<std::string>().empty()) {
                return truncate_utf8_prefix(it->get<std::string>(), 160);
            }
        }
    } catch (...) {}
    return {};
}

struct SideChatStep {
    std::string text;
    std::string reasoning;
    nlohmann::json content_parts = nlohmann::json::array();
    std::vector<ToolCall> calls;
    TextToolCallDiagnostic text_diagnostic;
    std::string finish_reason;
    bool completed = false;
};

ToolResult run_side_chat_tool(const SideChatToolset& tools, const ToolCall& call,
                              const std::atomic<bool>* abort_flag) {
    ToolResult result;
    try {
        result = tools.execute(call, abort_flag);
    } catch (const std::exception& error) {
        result = ToolResult{std::string("[Error] Tool execution failed: ") + error.what(), false};
    } catch (...) {
        result = ToolResult{"[Error] Tool execution failed", false};
    }
    if (result.output.size() > kMaxSideChatToolOutputBytes) {
        result.output = truncate_utf8_prefix(
            result.output, kMaxSideChatToolOutputBytes,
            "\n[side chat: output truncated; narrow the request to read the rest]");
    }
    return result;
}

} // namespace

void SideChatCancellation::cancel() {
    aborted.store(true);
    std::shared_ptr<LlmProvider> provider;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        provider = provider_.lock();
    }
    if (provider) provider->notify_cancelled_request();
}

void SideChatCancellation::bind_provider(const std::shared_ptr<LlmProvider>& provider) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        provider_ = provider;
    }
    if (aborted.load() && provider) provider->notify_cancelled_request();
}

std::string validate_side_chat_history(const std::vector<SideChatMessage>& history) {
    if (history.size() > kMaxSideChatHistoryMessages || history.size() % 2 != 0) {
        return "history must contain at most 100 complete user/assistant turns";
    }
    std::size_t bytes = 0;
    for (std::size_t index = 0; index < history.size(); ++index) {
        const auto& message = history[index];
        if (message.role != (index % 2 == 0 ? "user" : "assistant")) {
            return "history must alternate user and assistant messages";
        }
        if (trim_side_text(message.content).empty() && message.content_parts.empty()) return "history messages must not be empty";
        if (message.content.size() > kMaxSideChatHistoryBytes - bytes) {
            return "history exceeds 256 KiB";
        }
        bytes += message.content.size();
    }
    return {};
}

void remember_side_chat_exchange(std::vector<SideChatMessage>& history, std::string question,
                                 std::string answer, std::size_t max_messages) {
    if (trim_side_text(question).empty() || trim_side_text(answer).empty()) return;
    history.push_back({"user", std::move(question), {}});
    history.push_back({"assistant", std::move(answer), {}});
    std::size_t bytes = 0;
    for (const auto& message : history) bytes += message.content.size();
    std::size_t dropped = 0;
    while (dropped < history.size() &&
           (history.size() - dropped > max_messages || bytes > kMaxSideChatHistoryBytes)) {
        bytes -= history[dropped].content.size() + history[dropped + 1].content.size();
        dropped += 2;
    }
    history.erase(history.begin(), history.begin() + static_cast<std::ptrdiff_t>(dropped));
}

std::string side_question_tools_note(const SideQuestionResult& result) {
    constexpr std::size_t kListed = 6;
    const auto& used = result.tools_used;
    if (used.empty()) return {};
    std::string note = "(read-only tools: ";
    for (std::size_t index = 0; index < used.size() && index < kListed; ++index) {
        if (index > 0) note += "; ";
        note += used[index];
    }
    if (used.size() > kListed) note += "; +" + std::to_string(used.size() - kListed) + " more";
    return note + ")\n";
}

SideChatResult run_side_chat(
    std::shared_ptr<LlmProvider> provider,
    std::vector<ChatMessage> context,
    const std::string& question,
    const std::vector<SideChatMessage>& history,
    SideChatCancellation& cancellation,
    const SideChatStreamCallback& callback,
    const SideChatToolset& tools,
    const SideChatToolCallback& on_tool,
    const SideChatInputOptions& input) {
    SideChatResult result;
    auto& response = result.response;
    response.question = trim_side_text(question);
    response.error = validate_side_chat_history(history);
    if (response.error.empty() && ((response.question.empty() && input.content_parts.empty()) ||
        response.question.size() > (input.prepared_input ? kMaxSideChatHistoryBytes : kMaxSideQuestionBytes))) {
        response.error = response.question.empty() ? "question required" : "question too long";
    }
    if (!response.error.empty()) {
        response.status = SideQuestionStatus::InvalidQuestion;
        return result;
    }
    if (context.empty()) {
        response.status = SideQuestionStatus::ContextNotReady;
        response.error = "side-question context not ready";
        return result;
    }
    if (!provider) {
        response.status = SideQuestionStatus::ProviderUnavailable;
        response.error = "session provider unavailable";
        return result;
    }
    if (!provider->supports_tool_free_chat()) {
        response.status = SideQuestionStatus::ProviderUnavailable;
        response.error = "current model does not support read-only side chat; select another model";
        result.code = "SIDE_CHAT_PROVIDER_UNSUPPORTED";
        return result;
    }
    cancellation.bind_provider(provider);
    if (cancellation.aborted.load()) {
        response.status = SideQuestionStatus::Ok;
        result.cancelled = true;
        return result;
    }

    const bool tools_enabled = tools.enabled();
    std::vector<std::string> tool_names;
    std::vector<std::string> read_tool_names;
    if (tools_enabled) {
        for (const auto& definition : tools.definitions) {
            tool_names.push_back(definition.name);
            if (definition.name != kSideChatSendToMainTool) read_tool_names.push_back(definition.name);
        }
    }
    const std::vector<ToolDef> request_tools = tools_enabled ? tools.definitions : std::vector<ToolDef>{};

    ChatMessage instruction;
    instruction.role = "system";
    instruction.content =
        side_chat_instruction(read_tool_names, tools_enabled && tools.can_send_to_main);
    context.push_back(std::move(instruction));
    for (const auto& previous : history) {
        ChatMessage message;
        message.role = previous.role;
        message.content = previous.content;
        message.content_parts = previous.content_parts;
        context.push_back(std::move(message));
    }
    ChatMessage message;
    message.role = "user";
    message.content = response.question;
    message.content_parts = input.content_parts;
    context.push_back(std::move(message));

    auto& answer = response.answer;
    bool forbidden_tools = false;
    int tool_rounds = 0;
    int corrections = 0;
    int empty_retries = 0;
    bool tool_limit_reported = false;
    bool retry_notice_shown = false;
    const auto emit_tool = [&](const ToolCall& call, const char* status) {
        if (!on_tool) return;
        SideChatToolEvent event;
        event.call_id = call.id;
        event.name = tools.native_name ? tools.native_name(call.function_name) : call.function_name;
        event.target = side_chat_tool_target(call.function_arguments);
        event.status = status;
        on_tool(event);
    };
    const auto reset_step = [&](std::size_t step_start) {
        answer.resize(step_start);
        retry_notice_shown = false;
        if (callback) callback({}, true);
    };
    const auto notify_retry = [&](const SideChatRetryNotice& notice) {
        retry_notice_shown = true;
        if (input.on_retry) input.on_retry(notice);
    };
    // Only a step's first text is separated from the previous step's text.
    const auto append_visible = [&](const std::string& text, bool step_begins) {
        if (text.empty()) return;
        const std::string visible = (step_begins ? step_separator(answer) : std::string{}) + text;
        answer += visible;
        retry_notice_shown = false;
        if (callback) callback(visible, false);
    };

    ChatRequestOptions request_options;
    request_options.prompt_cache_key = input.conversation_key.empty()
        ? generate_uuid_v7() : input.conversation_key;
    try {
        while (true) {
            const std::size_t step_start = answer.size();
            SideChatStep step;
            provider->chat_stream_with_options(context, request_tools, request_options, [&](const StreamEvent& event) {
                if (cancellation.aborted.load()) return;
                switch (event.type) {
                case StreamEventType::Delta:
                    if (event.content.empty()) break;
                    append_visible(event.content, step.text.empty());
                    step.text += event.content;
                    break;
                case StreamEventType::ReasoningDelta:
                    // 重试已经接通:模型在思考但还没有正文,撤下「正在重试」。
                    if (retry_notice_shown) reset_step(step_start);
                    step.reasoning += event.content;
                    break;
                case StreamEventType::Retry:
                    step = SideChatStep{};
                    response.error.clear();
                    reset_step(step_start);
                    notify_retry(provider_retry_notice(event.provider_error, true));
                    break;
                case StreamEventType::RetryResume:
                    notify_retry(provider_retry_notice(event.provider_error, false));
                    break;
                case StreamEventType::ToolCall:
                case StreamEventType::ToolCallDelta:
                    if (retry_notice_shown) reset_step(step_start);
                    if (!tools_enabled) {
                        forbidden_tools = true;
                        response.error = "side-question response requested tools";
                        cancellation.cancel();
                    } else if (event.type == StreamEventType::ToolCall) {
                        step.calls.push_back(event.tool_call);
                    }
                    break;
                case StreamEventType::Error:
                    response.error = event.error.empty() ? "side-question provider call failed" : event.error;
                    break;
                case StreamEventType::Done:
                    step.completed = true;
                    step.text_diagnostic = event.text_tool_calls;
                    step.finish_reason = event.finish_reason;
                    if (event.content_parts.is_array()) step.content_parts = event.content_parts;
                    if (event.finish_reason == "tool_calls" && !tools_enabled) {
                        forbidden_tools = true;
                        response.error = "side-question response requested tools";
                    } else if (event.finish_reason == "error" && response.error.empty()) {
                        response.error = "side-question provider call failed";
                    }
                    break;
                default:
                    break;
                }
            }, &cancellation.aborted);

            if (cancellation.aborted.load() || forbidden_tools || !response.error.empty()) break;
            if (!step.completed) {
                response.error = "side-question stream ended before completion";
                break;
            }

            if (!step.calls.empty()) {
                if (tool_limit_reported) {
                    response.error = "side-question exceeded the tool-call limit";
                    break;
                }
                const bool over_limit = ++tool_rounds > kMaxSideChatToolRounds;
                ChatResponse assistant;
                assistant.content = step.text;
                assistant.reasoning_content = step.reasoning;
                assistant.content_parts = step.content_parts;
                assistant.tool_calls = step.calls;
                context.push_back(ToolExecutor::format_assistant_tool_calls(assistant));
                for (std::size_t index = 0; index < step.calls.size(); ++index) {
                    const auto& call = step.calls[index];
                    ToolResult tool_result;
                    if (over_limit) {
                        tool_result = ToolResult{
                            "[Error] Side chat tool-call limit reached. Answer now with the "
                            "information already gathered.", false};
                    } else if (index >= kMaxSideChatToolCallsPerRound) {
                        tool_result = ToolResult{
                            "[Error] Too many tool calls in one step; this call was skipped.", false};
                    } else {
                        emit_tool(call, "running");
                        tool_result = run_side_chat_tool(tools, call, &cancellation.aborted);
                        emit_tool(call, tool_result.success ? "success" : "error");
                    }
                    context.push_back(ToolExecutor::format_tool_result(call.id, tool_result));
                    if (cancellation.aborted.load()) break;
                }
                if (cancellation.aborted.load()) break;
                tool_limit_reported = over_limit;
                continue;
            }

            // 模型把工具调用写成了正文(尖括号 / JSON 标记)。OpenAI 兼容 provider
            // 在带工具时会扣住标记并上报 Rejected;其它 provider 或漏网的情况由
            // 可疑级扫描兜底。标记绝不留在回答里:丢掉本步正文,要求模型重来。
            TextToolCallDiagnostic diagnostic = step.text_diagnostic;
            if (diagnostic.outcome != TextToolCallDiagnostic::Outcome::Rejected) {
                diagnostic = TextToolCallDiagnostic{};
                if (auto suspicious = detect_suspicious_text_tool_call(step.text)) {
                    diagnostic = std::move(*suspicious);
                }
            }
            if (diagnostic.outcome != TextToolCallDiagnostic::Outcome::Rejected) {
                // 看的是**这一步**有没有正文,不是各步拼起来的回答:先说「我看一下」、
                // 查了文件、最后一步却是空的,以前会被当成正常答完,用户只看到半句话。
                if (!trim_side_text(step.text).empty() &&
                    !agent::is_placeholder_only_reply(step.text)) break;
                reset_step(step_start);
                const bool truncated = step.finish_reason == "length";
                LOG_WARN("[side-chat] empty reply finish_reason=" + step.finish_reason +
                         " reasoning_bytes=" + std::to_string(step.reasoning.size()) +
                         " tool_rounds=" + std::to_string(tool_rounds) +
                         " retries=" + std::to_string(empty_retries) + "/" +
                         std::to_string(kMaxSideChatEmptyReplyRetries));
                if (empty_retries >= kMaxSideChatEmptyReplyRetries) {
                    result.code = kSideChatEmptyResponseCode;
                    response.error = "模型连续 " + std::to_string(empty_retries + 1) +
                        " 次没有给出回答" + (truncated ? "(思考用完了输出额度)" : "") +
                        ",请重试或换用其它模型。";
                    break;
                }
                ++empty_retries;
                SideChatRetryNotice notice;
                notice.reason = SideChatRetryNotice::Reason::EmptyReply;
                notice.attempt = empty_retries;
                notice.max_attempts = kMaxSideChatEmptyReplyRetries;
                notify_retry(notice);
                ChatMessage nudge;
                nudge.role = "user";
                nudge.content = empty_reply_nudge(truncated);
                context.push_back(std::move(nudge));
                continue;
            }
            const std::string kept =
                agent::detail::text_tool_call_rejected_persisted_content(step.text, diagnostic);
            reset_step(step_start);
            if (corrections < kMaxSideChatTextToolCallCorrections) {
                ++corrections;
                if (!kept.empty()) {
                    ChatMessage rejected;
                    rejected.role = "assistant";
                    rejected.content = kept;
                    rejected.reasoning_content = step.reasoning;
                    context.push_back(std::move(rejected));
                }
                ChatMessage correction;
                correction.role = "user";
                correction.content = text_tool_call_correction(diagnostic, tool_names);
                context.push_back(std::move(correction));
                continue;
            }
            append_visible(kept, true);
            if (trim_side_text(answer).empty()) {
                response.error = "side chat model kept writing tool calls as plain text";
            }
            break;
        }
    } catch (const std::exception& error) {
        response.error = error.what();
    } catch (...) {
        response.error = "side-question provider call failed";
    }
    result.cancelled = cancellation.aborted.load() && !forbidden_tools;
    if (result.cancelled) {
        response.error.clear();
    } else if (response.error.empty() && trim_side_text(answer).empty()) {
        response.error = "side-question response was empty";
    }
    response.status = response.error.empty() ? SideQuestionStatus::Ok : SideQuestionStatus::Failed;
    if (!result.cancelled && response.status == SideQuestionStatus::Ok) provider->record_successful_chat();
    return result;
}

} // namespace acecode
