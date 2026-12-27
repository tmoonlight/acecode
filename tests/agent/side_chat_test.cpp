#include <gtest/gtest.h>

#include "agent/side_question/side_chat.hpp"
#include "web/handlers/side_chat_handler.hpp"
#include "agent/side_question/side_question_service.hpp"

#include <future>

namespace {

class SideStreamProvider : public acecode::LlmProvider {
public:
    std::vector<acecode::ChatMessage> received;
    std::vector<std::vector<acecode::ChatMessage>> requests;
    std::vector<std::vector<acecode::ToolDef>> tool_requests;
    std::vector<std::string> conversation_keys;
    std::function<void(const acecode::StreamCallback&, std::atomic<bool>*)> emit;
    int calls = 0;
    bool tool_free = true;
    bool expect_no_tools = true;

    acecode::ChatResponse chat(const std::vector<acecode::ChatMessage>&,
                               const std::vector<acecode::ToolDef>&) override { return {}; }
    void chat_stream_with_options(const std::vector<acecode::ChatMessage>& messages,
        const std::vector<acecode::ToolDef>& tools, const acecode::ChatRequestOptions& options,
        const acecode::StreamCallback& callback, std::atomic<bool>* abort) override {
        conversation_keys.push_back(options.prompt_cache_key);
        chat_stream(messages, tools, callback, abort);
    }
    void chat_stream(const std::vector<acecode::ChatMessage>& messages,
                     const std::vector<acecode::ToolDef>& tools,
                     const acecode::StreamCallback& callback,
                     std::atomic<bool>* abort) override {
        ++calls;
        received = messages;
        requests.push_back(messages);
        tool_requests.push_back(tools);
        if (expect_no_tools) EXPECT_TRUE(tools.empty());
        ASSERT_NE(abort, nullptr);
        if (emit) emit(callback, abort);
    }
    std::string name() const override { return "side-stream-test"; }
    std::string model() const override { return "side-stream-test"; }
    bool is_authenticated() override { return true; }
    bool supports_tool_free_chat() const override { return tool_free; }
    void set_model(const std::string&) override {}
};

void event(const acecode::StreamCallback& callback, acecode::StreamEventType type,
           std::string content = {}) {
    acecode::StreamEvent value;
    value.type = type;
    value.content = std::move(content);
    if (type == acecode::StreamEventType::Done) value.finish_reason = "stop";
    if (type == acecode::StreamEventType::Error) value.error = "upstream unavailable";
    callback(value);
}

void tool_call(const acecode::StreamCallback& callback, const std::string& id,
               const std::string& name, const std::string& arguments) {
    acecode::StreamEvent value;
    value.type = acecode::StreamEventType::ToolCall;
    value.tool_call = {id, name, arguments};
    value.tool_index = 0;
    callback(value);
}

void done_with_tool_calls(const acecode::StreamCallback& callback) {
    acecode::StreamEvent value;
    value.type = acecode::StreamEventType::Done;
    value.finish_reason = "tool_calls";
    callback(value);
}

// 只读工具集替身:记录收到的调用,回填固定内容。
acecode::SideChatToolset read_toolset(std::vector<acecode::ToolCall>& executed,
                                      const std::string& output = "FILE CONTENT") {
    acecode::SideChatToolset tools;
    tools.definitions = {{"file_read", "Read a file", nlohmann::json{{"type", "object"}}}};
    tools.execute = [&executed, output](const acecode::ToolCall& call, const std::atomic<bool>*) {
        executed.push_back(call);
        return acecode::ToolResult{output, true};
    };
    return tools;
}

std::vector<acecode::ChatMessage> main_context() {
    acecode::ChatMessage message;
    message.role = "system";
    message.content = "main context";
    return {message};
}

using acecode::StreamEventType;
using acecode::SideQuestionStatus;

TEST(SideChat, FollowupUsesDetachedHistoryAndRealDeltasWithoutMutatingSource) {
    auto provider = std::make_shared<SideStreamProvider>();
    provider->emit = [](const auto& callback, auto*) {
        event(callback, StreamEventType::Delta, "second ");
        event(callback, StreamEventType::Delta, "answer");
        event(callback, StreamEventType::Done);
    };
    auto context = main_context();
    std::vector<acecode::SideChatMessage> history{{"user", "first question"}, {"assistant", "first answer"}};
    std::vector<std::string> deltas;
    acecode::SideChatCancellation cancellation;
    const auto result = acecode::run_side_chat(provider, context, "  follow up  ", history,
        cancellation, [&](const auto& delta, bool reset) { EXPECT_FALSE(reset); deltas.push_back(delta); });
    EXPECT_EQ(result.response.status, SideQuestionStatus::Ok);
    EXPECT_EQ(result.response.answer, "second answer");
    EXPECT_FALSE(result.cancelled);
    EXPECT_EQ(deltas, (std::vector<std::string>{"second ", "answer"}));
    ASSERT_EQ(provider->received.size(), 5u);
    EXPECT_EQ(provider->received[0].content, "main context");
    EXPECT_NE(provider->received[1].content.find("read-only side conversation"), std::string::npos);
    EXPECT_EQ(provider->received[2].content, "first question");
    EXPECT_EQ(provider->received[3].content, "first answer");
    EXPECT_EQ(provider->received[4].content, "follow up");
    EXPECT_EQ(context.size(), 1u);
    EXPECT_EQ(history.size(), 2u);
}

TEST(SideChat, RetryDiscardsProvisionalAnswerBeforeAcceptingNewDeltas) {
    auto provider = std::make_shared<SideStreamProvider>();
    provider->emit = [](const auto& callback, auto*) {
        event(callback, StreamEventType::Delta, "discard me");
        event(callback, StreamEventType::Retry);
        event(callback, StreamEventType::RetryResume);
        event(callback, StreamEventType::Delta, "replacement");
        event(callback, StreamEventType::Done);
    };
    acecode::SideChatCancellation cancellation;
    std::string visible;
    int resets = 0;
    const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation,
        [&](const auto& delta, bool reset) { if (reset) { visible.clear(); ++resets; } else visible += delta; });
    EXPECT_EQ(result.response.status, SideQuestionStatus::Ok);
    EXPECT_EQ(result.response.answer, "replacement");
    EXPECT_EQ(visible, "replacement");
    EXPECT_EQ(resets, 1);
}

TEST(SideChat, StopPreservesPartialAnswerAndUsesIndependentAbort) {
    auto provider = std::make_shared<SideStreamProvider>();
    std::atomic<bool> main_abort{false};
    acecode::SideChatCancellation cancellation;
    provider->emit = [&](const auto& callback, auto* abort) {
        EXPECT_NE(abort, &main_abort);
        event(callback, StreamEventType::Delta, "partial");
        cancellation.cancel();
        EXPECT_TRUE(abort->load());
        event(callback, StreamEventType::Delta, "late output");
        event(callback, StreamEventType::Error);
    };
    const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation, {});
    EXPECT_EQ(result.response.status, SideQuestionStatus::Ok);
    EXPECT_TRUE(result.cancelled);
    EXPECT_EQ(result.response.answer, "partial");
    EXPECT_FALSE(main_abort.load());
}

TEST(SideChat, CancelBeforeProviderCallDoesNotInvokeModel) {
    auto provider = std::make_shared<SideStreamProvider>();
    acecode::SideChatCancellation cancellation;
    cancellation.cancel();
    const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation, {});
    EXPECT_TRUE(result.cancelled);
    EXPECT_EQ(result.response.status, SideQuestionStatus::Ok);
    EXPECT_EQ(provider->calls, 0);
}

TEST(SideChat, StopWakesLongRetryWait) {
    auto provider = std::make_shared<SideStreamProvider>();
    acecode::SideChatCancellation cancellation;
    std::promise<void> waiting;
    provider->emit = [&](const auto& callback, auto* abort) {
        event(callback, StreamEventType::Delta, "partial");
        waiting.set_value();
        EXPECT_TRUE(provider->wait_for_retry(std::chrono::seconds(30), abort));
    };
    auto pending = std::async(std::launch::async, [&] {
        return acecode::run_side_chat(provider, main_context(), "q", {}, cancellation, {});
    });
    const auto started = waiting.get_future().wait_for(std::chrono::seconds(2));
    if (started != std::future_status::ready) cancellation.cancel();
    ASSERT_EQ(started, std::future_status::ready);
    cancellation.cancel();
    EXPECT_EQ(pending.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_TRUE(pending.get().cancelled);
}

TEST(SideChat, CancellationDoesNotShortenMainRetryBackoffOnSharedProvider) {
    auto provider = std::make_shared<SideStreamProvider>();
    acecode::SideChatCancellation cancellation;
    cancellation.bind_provider(provider);
    std::atomic<bool> main_abort{false};
    std::promise<void> waiting;
    auto main_wait = std::async(std::launch::async, [&] {
        waiting.set_value();
        return provider->wait_for_retry(std::chrono::seconds(30), &main_abort);
    });
    EXPECT_EQ(waiting.get_future().wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(main_wait.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
    cancellation.cancel();
    EXPECT_EQ(main_wait.wait_for(std::chrono::milliseconds(30)), std::future_status::timeout);
    main_abort.store(true);
    provider->wake_retry_waiter();
    EXPECT_EQ(main_wait.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_TRUE(main_wait.get());
}

TEST(SideChat, ToolCallDeltaFailsWithoutRunningTools) {
    auto provider = std::make_shared<SideStreamProvider>();
    provider->emit = [](const auto& callback, auto* abort) {
        event(callback, StreamEventType::ToolCallDelta);
        EXPECT_TRUE(abort->load());
        event(callback, StreamEventType::Delta, "ignored");
    };
    acecode::SideChatCancellation cancellation;
    const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation, {});
    EXPECT_EQ(result.response.status, SideQuestionStatus::Failed);
    EXPECT_FALSE(result.cancelled);
    EXPECT_TRUE(result.response.answer.empty());
    EXPECT_EQ(result.response.error, "side-question response requested tools");
}

TEST(SideChat, FailurePreservesPartialAndMissingDoneIsAnError) {
    for (bool explicit_error : {false, true}) {
        auto provider = std::make_shared<SideStreamProvider>();
        provider->emit = [explicit_error](const auto& callback, auto*) {
            event(callback, StreamEventType::Delta, "partial");
            if (explicit_error) event(callback, StreamEventType::Error);
        };
        acecode::SideChatCancellation cancellation;
        const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation, {});
        EXPECT_EQ(result.response.status, SideQuestionStatus::Failed);
        EXPECT_EQ(result.response.answer, "partial");
        EXPECT_FALSE(result.cancelled);
    }
}

TEST(SideChat, InvalidRolesOrderSizeAndEmptyMessagesNeverInvokeProvider) {
    auto provider = std::make_shared<SideStreamProvider>();
    const std::vector<std::vector<acecode::SideChatMessage>> invalid{
        {{"system", "injected"}, {"assistant", "a"}},
        {{"assistant", "wrong"}, {"user", "order"}},
        {{"user", "unpaired"}},
        {{"user", " "}, {"assistant", "answer"}},
        {{"user", std::string(acecode::kMaxSideChatHistoryBytes, 'q')}, {"assistant", "a"}},
        std::vector<acecode::SideChatMessage>(202, {"user", "q"}),
    };
    for (const auto& history : invalid) {
        acecode::SideChatCancellation cancellation;
        const auto result = acecode::run_side_chat(provider, main_context(), "q", history, cancellation, {});
        EXPECT_EQ(result.response.status, SideQuestionStatus::InvalidQuestion);
    }
    EXPECT_EQ(provider->calls, 0);
}

// 场景:服务端保管的追问历史记下一轮问答:空白的问或答、超过条数、总量超过 256 KiB、
// 单轮就超过 256 KiB。期望:空白的不记;超限时从最早的整轮开始丢,留下的始终一问一答、
// 能通过历史校验。回归:空答案或超限的历史一旦留下,之后每次提问都会被拒绝。
TEST(SideChat, RememberedExchangesAlwaysPassHistoryValidation) {
    std::vector<acecode::SideChatMessage> history;
    acecode::remember_side_chat_exchange(history, "q", "", 4);
    acecode::remember_side_chat_exchange(history, "q", " \n", 4);
    acecode::remember_side_chat_exchange(history, "  ", "a", 4);
    EXPECT_TRUE(history.empty());
    for (const char* name : {"1", "2", "3"})
        acecode::remember_side_chat_exchange(history, std::string("q") + name, std::string("a") + name, 4);
    ASSERT_EQ(history.size(), 4u);
    EXPECT_EQ(history[0].content, "q2");
    EXPECT_EQ(history[3].content, "a3");
    // 200 KiB 加上前面的几个字节没超;再来 100 KiB 就超了,最早的几轮让位。
    acecode::remember_side_chat_exchange(history, "big", std::string(200 * 1024, 'x'), 20);
    EXPECT_EQ(history.size(), 6u);
    acecode::remember_side_chat_exchange(history, "next", std::string(100 * 1024, 'y'), 20);
    ASSERT_EQ(history.size(), 2u);
    EXPECT_EQ(history[0].content, "next");
    EXPECT_EQ(acecode::validate_side_chat_history(history), "");
    acecode::remember_side_chat_exchange(history, "huge", std::string(300 * 1024, 'z'), 20);
    EXPECT_TRUE(history.empty());
}

TEST(SideChat, ContextAndProviderAreRequiredAndEmptyCompletionFails) {
    auto provider = std::make_shared<SideStreamProvider>();
    acecode::SideChatCancellation cancellation;
    EXPECT_EQ(acecode::run_side_chat(provider, {}, "q", {}, cancellation, {}).response.status,
              SideQuestionStatus::ContextNotReady);
    EXPECT_EQ(acecode::run_side_chat(nullptr, main_context(), "q", {}, cancellation, {}).response.status,
              SideQuestionStatus::ProviderUnavailable);
    provider->emit = [](const auto& callback, auto*) { event(callback, StreamEventType::Done); };
    EXPECT_EQ(acecode::run_side_chat(provider, main_context(), "q", {}, cancellation, {}).response.status,
              SideQuestionStatus::Failed);
}

TEST(SideChat, NativeAgentProviderWithoutToolFreeCapabilityIsNeverInvoked) {
    auto provider = std::make_shared<SideStreamProvider>();
    provider->tool_free = false;
    acecode::SideChatCancellation cancellation;
    const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation, {});
    EXPECT_EQ(result.code, "SIDE_CHAT_PROVIDER_UNSUPPORTED");
    EXPECT_EQ(result.response.status, SideQuestionStatus::ProviderUnavailable);
    EXPECT_EQ(provider->calls, 0);
}

// 场景:侧边对话里模型先说一句、调用只读工具 file_read,拿到结果后再作答。
// 期望:工具只执行一次;第二次请求带上 assistant 工具调用与 tool 结果;回答把两步
// 正文用空行拼起来,流式增量与最终回答一致;工具事件先 running 后 success 并带路径。
// 回归:侧边对话不带工具表时,模型照着主会话历史把 bash 调用写成尖括号正文显示出来。
TEST(SideChat, ReadOnlyToolResultFeedsBackBeforeFinalAnswer) {
    auto provider = std::make_shared<SideStreamProvider>();
    provider->expect_no_tools = false;
    provider->emit = [&](const auto& callback, auto*) {
        if (provider->calls == 1) {
            event(callback, StreamEventType::Delta, "先看一下。");
            tool_call(callback, "call_1", "file_read", R"({"file_path":"src/a.cpp"})");
            done_with_tool_calls(callback);
            return;
        }
        event(callback, StreamEventType::Delta, "答案");
        event(callback, StreamEventType::Done);
    };
    std::vector<acecode::ToolCall> executed;
    std::vector<acecode::SideChatToolEvent> tool_events;
    std::string streamed;
    acecode::SideChatCancellation cancellation;
    const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation,
        [&](const auto& delta, bool reset) { EXPECT_FALSE(reset); streamed += delta; },
        read_toolset(executed), [&](const auto& tool) { tool_events.push_back(tool); });
    EXPECT_EQ(result.response.status, SideQuestionStatus::Ok);
    EXPECT_EQ(result.response.answer, "先看一下。\n\n答案");
    EXPECT_EQ(streamed, result.response.answer);
    ASSERT_EQ(executed.size(), 1u);
    EXPECT_EQ(executed[0].id, "call_1");
    ASSERT_EQ(provider->calls, 2);
    ASSERT_EQ(provider->tool_requests[0].size(), 1u);
    EXPECT_EQ(provider->tool_requests[0][0].name, "file_read");
    // 指令点名可用的只读工具,并说明命令 / 编辑类工具在侧边对话里不可用。
    EXPECT_NE(provider->requests[0][1].content.find("only these read-only tools: file_read"),
              std::string::npos);
    const auto& second = provider->requests[1];
    ASSERT_GE(second.size(), 2u);
    const auto& assistant = second[second.size() - 2];
    EXPECT_EQ(assistant.role, "assistant");
    ASSERT_TRUE(assistant.tool_calls.is_array());
    ASSERT_EQ(assistant.tool_calls.size(), 1u);
    EXPECT_EQ(assistant.tool_calls[0]["function"]["name"], "file_read");
    EXPECT_EQ(second.back().role, "tool");
    EXPECT_EQ(second.back().tool_call_id, "call_1");
    EXPECT_EQ(second.back().content, "FILE CONTENT");
    ASSERT_EQ(provider->conversation_keys.size(), 2u);
    EXPECT_FALSE(provider->conversation_keys.front().empty());
    EXPECT_EQ(provider->conversation_keys.front(), provider->conversation_keys.back());
    ASSERT_EQ(tool_events.size(), 2u);
    EXPECT_EQ(tool_events[0].status, "running");
    EXPECT_EQ(tool_events[0].target, "src/a.cpp");
    EXPECT_EQ(tool_events[1].status, "success");
}

// 场景:provider 不扣住文本调用标记(非 OpenAI 兼容通道),模型仍把 bash 调用写成
// 尖括号正文。期望:这一步正文经 reset 丢弃,追加纠正提示(点名只读工具、说明不能
// 跑命令)后重试;最终回答不含尖括号标记,也没有执行任何工具。
TEST(SideChat, TextToolCallMarkupIsDiscardedAndCorrected) {
    auto provider = std::make_shared<SideStreamProvider>();
    provider->expect_no_tools = false;
    provider->emit = [&](const auto& callback, auto*) {
        if (provider->calls == 1) {
            event(callback, StreamEventType::Delta,
                  "<invoke name=\"bash\">\n<parameter name=\"command\">ls</parameter>\n</invoke>");
        } else {
            event(callback, StreamEventType::Delta, "plain answer");
        }
        event(callback, StreamEventType::Done);
    };
    std::vector<acecode::ToolCall> executed;
    std::string visible;
    int resets = 0;
    acecode::SideChatCancellation cancellation;
    const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation,
        [&](const auto& delta, bool reset) {
            if (reset) { visible.clear(); ++resets; } else visible += delta;
        }, read_toolset(executed));
    EXPECT_EQ(result.response.status, SideQuestionStatus::Ok);
    EXPECT_EQ(result.response.answer, "plain answer");
    EXPECT_EQ(visible, "plain answer");
    EXPECT_EQ(resets, 1);
    EXPECT_TRUE(executed.empty());
    ASSERT_EQ(provider->calls, 2);
    const auto& correction = provider->requests[1].back();
    EXPECT_EQ(correction.role, "user");
    EXPECT_NE(correction.content.find("file_read"), std::string::npos);
    EXPECT_NE(correction.content.find("Shell commands"), std::string::npos);
}

// 场景:OpenAI 兼容 provider 已把标记扣住,只在 Done 上报 Rejected,本步正文为空。
// 期望:同样走纠正重试,而不是被判成「空回复」失败。
TEST(SideChat, ProviderRejectedTextToolCallTriggersCorrectionNotEmptyFailure) {
    auto provider = std::make_shared<SideStreamProvider>();
    provider->expect_no_tools = false;
    provider->emit = [&](const auto& callback, auto*) {
        if (provider->calls == 1) {
            acecode::StreamEvent done;
            done.type = StreamEventType::Done;
            done.finish_reason = "stop";
            done.text_tool_calls.outcome = acecode::TextToolCallDiagnostic::Outcome::Rejected;
            done.text_tool_calls.reason = "unknown_tool";
            done.text_tool_calls.error = "Unknown tool: bash";
            callback(done);
            return;
        }
        event(callback, StreamEventType::Delta, "ok");
        event(callback, StreamEventType::Done);
    };
    std::vector<acecode::ToolCall> executed;
    acecode::SideChatCancellation cancellation;
    const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation, {},
                                               read_toolset(executed));
    EXPECT_EQ(result.response.status, SideQuestionStatus::Ok);
    EXPECT_EQ(result.response.answer, "ok");
    EXPECT_EQ(provider->calls, 2);
}

// 场景:模型每次(1 次 + 全部纠正)都写调用标记。期望:不再重试;标记前有正文时
// 只保留那段正文作为回答,没有正文时报错 —— 两种情况都不会把尖括号标记显示出来。
TEST(SideChat, PersistentTextToolCallsKeepOnlyProseOrFail) {
    for (bool with_prose : {true, false}) {
        auto provider = std::make_shared<SideStreamProvider>();
        provider->expect_no_tools = false;
        provider->emit = [with_prose](const auto& callback, auto*) {
            event(callback, StreamEventType::Delta,
                  std::string(with_prose ? "前言\n" : "") +
                  "<function_calls>\n<invoke name=\"bash\">\n</invoke>\n</function_calls>");
            event(callback, StreamEventType::Done);
        };
        std::vector<acecode::ToolCall> executed;
        acecode::SideChatCancellation cancellation;
        const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation,
                                                   {}, read_toolset(executed));
        EXPECT_EQ(provider->calls, 1 + acecode::kMaxSideChatTextToolCallCorrections);
        EXPECT_EQ(result.response.answer.find('<'), std::string::npos);
        if (with_prose) {
            EXPECT_EQ(result.response.status, SideQuestionStatus::Ok);
            EXPECT_EQ(result.response.answer, "前言");
        } else {
            EXPECT_EQ(result.response.status, SideQuestionStatus::Failed);
        }
    }
}

// 场景:先说半句、查了文件,最后一步既没有正文也没有工具调用。
// 期望:自动追问一次并得到真正的回答;前一步的半句话保留。
// 回归:以前看的是各步拼起来的回答是否为空,这种情况被当成正常答完,用户只看到
// 「我先看一下」和一行工具,没有回答也没有报错(用户反馈「没有任何回复」)。
TEST(SideChat, EmptyStepAfterAToolCallIsRetriedInsteadOfCountingAsAnswered) {
    auto provider = std::make_shared<SideStreamProvider>();
    provider->expect_no_tools = false;
    provider->emit = [&](const auto& callback, auto*) {
        if (provider->calls == 1) {
            event(callback, StreamEventType::Delta, "我先看一下");
            tool_call(callback, "call_1", "file_read", "{}");
            done_with_tool_calls(callback);
            return;
        }
        if (provider->calls == 2) event(callback, StreamEventType::ReasoningDelta, "只有思考");
        else event(callback, StreamEventType::Delta, "真正的回答");
        event(callback, StreamEventType::Done);
    };
    std::vector<acecode::ToolCall> executed;
    std::vector<acecode::SideChatRetryNotice> notices;
    acecode::SideChatInputOptions input;
    input.on_retry = [&notices](const auto& notice) { notices.push_back(notice); };
    acecode::SideChatCancellation cancellation;
    const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation, {},
                                               read_toolset(executed), {}, input);
    EXPECT_EQ(result.response.status, SideQuestionStatus::Ok);
    EXPECT_EQ(result.response.answer, "我先看一下\n\n真正的回答");
    ASSERT_EQ(provider->calls, 3);
    EXPECT_EQ(provider->requests[2].back().role, "user");
    EXPECT_NE(provider->requests[2].back().content.find("previous reply was empty"), std::string::npos);
    ASSERT_EQ(notices.size(), 1u);
    EXPECT_EQ(notices[0].reason, acecode::SideChatRetryNotice::Reason::EmptyReply);
    EXPECT_EQ(notices[0].attempt, 1);
    EXPECT_EQ(notices[0].max_attempts, acecode::kMaxSideChatEmptyReplyRetries);
}

// 场景:模型每次都回空(分别是:什么都没有、只有空白、只有省略号、思考用完输出额度)。
// 期望:1 次加 2 次重试后停下,给出中文说明和专门的错误码;因额度截断时说明里写清楚,
// 追问也换成「少想一点直接答」。回归:以前一次都不重试,只显示一行英文。
TEST(SideChat, PersistentlyEmptyRepliesStopWithAReadableError) {
    struct Case { const char* text; const char* finish; };
    for (const auto& item : {Case{"", "stop"}, Case{" \n ", "stop"}, Case{"\xE2\x80\xA6", "stop"},
                             Case{"", "length"}}) {
        auto provider = std::make_shared<SideStreamProvider>();
        provider->emit = [item](const auto& callback, auto*) {
            if (*item.text) event(callback, StreamEventType::Delta, item.text);
            acecode::StreamEvent done;
            done.type = StreamEventType::Done;
            done.finish_reason = item.finish;
            callback(done);
        };
        acecode::SideChatCancellation cancellation;
        const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation, {});
        const bool truncated = std::string(item.finish) == "length";
        EXPECT_EQ(provider->calls, 1 + acecode::kMaxSideChatEmptyReplyRetries);
        EXPECT_EQ(result.response.status, SideQuestionStatus::Failed);
        EXPECT_EQ(result.code, acecode::kSideChatEmptyResponseCode);
        EXPECT_NE(result.response.error.find("模型连续 3 次没有给出回答"), std::string::npos);
        EXPECT_EQ(result.response.error.find("思考用完了输出额度") != std::string::npos, truncated);
        EXPECT_EQ(provider->requests.back().back().content.find("output token limit") != std::string::npos,
                  truncated);
        EXPECT_TRUE(result.response.answer.empty());
    }
}

// 场景:模型服务限流,provider 退避后重新接通,先思考再回答。
// 期望:界面依次收到「等待重试」(原因、次数、等待时长)与「已重新发起」;模型一开始
// 思考就收到一次普通重置,撤下重试提示。回归:以前重试时窗口只有「思考中…」,服务一直
// 不恢复就一直转圈,用户以为没有任何回复。
TEST(SideChat, ProviderRetriesAreReportedUntilTheModelResponds) {
    auto provider = std::make_shared<SideStreamProvider>();
    provider->emit = [](const auto& callback, auto*) {
        acecode::StreamEvent retry;
        retry.type = StreamEventType::Retry;
        retry.provider_error.status_code = 429;
        retry.provider_error.retry_attempt = 2;
        retry.provider_error.retry_max_attempts = -1;
        retry.provider_error.retry_delay_ms = 4000;
        callback(retry);
        retry.type = StreamEventType::RetryResume;
        callback(retry);
        event(callback, StreamEventType::ReasoningDelta, "想一想");
        event(callback, StreamEventType::ReasoningDelta, "再想一想");
        event(callback, StreamEventType::Delta, "答案");
        event(callback, StreamEventType::Done);
    };
    std::vector<std::string> seen;
    acecode::SideChatInputOptions input;
    input.on_retry = [&seen](const acecode::SideChatRetryNotice& notice) {
        EXPECT_EQ(notice.reason, acecode::SideChatRetryNotice::Reason::RateLimited);
        EXPECT_EQ(notice.attempt, 2);
        seen.push_back(notice.waiting ? "wait " + std::to_string(notice.delay_ms) : "resumed");
    };
    acecode::SideChatCancellation cancellation;
    const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation,
        [&seen](const auto& delta, bool reset) { seen.push_back(reset ? "reset" : delta); }, {}, {}, input);
    EXPECT_EQ(result.response.status, SideQuestionStatus::Ok);
    EXPECT_EQ(seen, (std::vector<std::string>{"reset", "wait 4000", "resumed", "reset", "答案"}));
}

// 场景:重试说明写进 side_chat_reset 帧。期望:三种原因各有固定名字,界面据此选文案。
TEST(SideChatProtocol, RetryNoticeIsSerializedForTheResetFrame) {
    using Reason = acecode::SideChatRetryNotice::Reason;
    acecode::SideChatRetryNotice notice;
    notice.reason = Reason::RateLimited;
    notice.waiting = true;
    notice.attempt = 3;
    notice.delay_ms = 8000;
    EXPECT_EQ(acecode::web::side_chat_retry_payload(notice),
              (nlohmann::json{{"reason", "rate_limited"}, {"waiting", true}, {"attempt", 3},
                              {"max_attempts", -1}, {"delay_ms", 8000}}));
    notice.reason = Reason::Unavailable;
    EXPECT_EQ(acecode::web::side_chat_retry_payload(notice)["reason"], "unavailable");
    notice.reason = Reason::EmptyReply;
    EXPECT_EQ(acecode::web::side_chat_retry_payload(notice)["reason"], "empty_reply");
}

// 场景:模型每一步都继续调用工具。期望:执行满 kMaxSideChatToolRounds 轮后,下一轮
// 的调用只回填「已达上限」而不执行,再给一轮作答;仍调用工具则以错误结束,不会无限循环。
TEST(SideChat, ToolRoundLimitStopsRunawayLoops) {
    auto provider = std::make_shared<SideStreamProvider>();
    provider->expect_no_tools = false;
    provider->emit = [&](const auto& callback, auto*) {
        tool_call(callback, "call_" + std::to_string(provider->calls), "file_read", "{}");
        done_with_tool_calls(callback);
    };
    std::vector<acecode::ToolCall> executed;
    acecode::SideChatCancellation cancellation;
    const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation, {},
                                               read_toolset(executed));
    EXPECT_EQ(executed.size(), static_cast<std::size_t>(acecode::kMaxSideChatToolRounds));
    ASSERT_EQ(provider->calls, acecode::kMaxSideChatToolRounds + 2);
    EXPECT_NE(provider->requests.back().back().content.find("limit reached"), std::string::npos);
    EXPECT_EQ(result.response.status, SideQuestionStatus::Failed);
    EXPECT_NE(result.response.error.find("tool-call limit"), std::string::npos);
}

// 场景:工具之后的第二步流式中途 provider 重试。期望:reset 只丢弃第二步的临时正文,
// 第一步正文保留;按「工具事件处记下步起点、reset 截回起点」的前端规则重放结果与回答一致。
TEST(SideChat, RetryInLaterStepKeepsEarlierStepText) {
    auto provider = std::make_shared<SideStreamProvider>();
    provider->expect_no_tools = false;
    provider->emit = [&](const auto& callback, auto*) {
        if (provider->calls == 1) {
            event(callback, StreamEventType::Delta, "A");
            tool_call(callback, "call_1", "file_read", "{}");
            done_with_tool_calls(callback);
            return;
        }
        event(callback, StreamEventType::Delta, "draft");
        event(callback, StreamEventType::Retry);
        event(callback, StreamEventType::RetryResume);
        event(callback, StreamEventType::Delta, "B");
        event(callback, StreamEventType::Done);
    };
    std::vector<acecode::ToolCall> executed;
    std::string visible;
    std::size_t step_start = 0;
    acecode::SideChatCancellation cancellation;
    const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation,
        [&](const auto& delta, bool reset) {
            if (reset) visible.resize(step_start); else visible += delta;
        }, read_toolset(executed), [&](const auto& tool) {
            if (tool.status == "running") step_start = visible.size();
        });
    EXPECT_EQ(result.response.status, SideQuestionStatus::Ok);
    EXPECT_EQ(result.response.answer, "A\n\nB");
    EXPECT_EQ(visible, result.response.answer);
}

// 场景:工具执行期间用户点停止。期望:不再发起下一步模型请求,结果为 cancelled,
// 已经流出的正文保留。
TEST(SideChat, StopDuringToolExecutionEndsWithoutAnotherModelCall) {
    auto provider = std::make_shared<SideStreamProvider>();
    provider->expect_no_tools = false;
    provider->emit = [&](const auto& callback, auto*) {
        event(callback, StreamEventType::Delta, "A");
        tool_call(callback, "call_1", "file_read", "{}");
        done_with_tool_calls(callback);
    };
    acecode::SideChatCancellation cancellation;
    acecode::SideChatToolset tools;
    tools.definitions = {{"file_read", "Read a file", nlohmann::json{{"type", "object"}}}};
    tools.execute = [&](const acecode::ToolCall&, const std::atomic<bool>* abort) {
        cancellation.cancel();
        EXPECT_TRUE(abort && abort->load());
        return acecode::ToolResult{"x", true};
    };
    const auto result = acecode::run_side_chat(provider, main_context(), "q", {}, cancellation, {},
                                               tools);
    EXPECT_TRUE(result.cancelled);
    EXPECT_EQ(result.response.answer, "A");
    EXPECT_EQ(provider->calls, 1);
}

// 场景:Web 侧边对话带上「发到主会话」工具,模型照用户要求调用它。期望:指令把它
// 和只读工具分开讲(只在用户要求时用、每条都要用户确认、主会话看不到侧边对话),
// 调用交给工具集执行,结果回填后模型继续作答。
TEST(SideChat, SendToMainToolIsDescribedSeparatelyAndItsResultFeedsBack) {
    auto provider = std::make_shared<SideStreamProvider>();
    provider->expect_no_tools = false;
    provider->emit = [&](const auto& callback, auto*) {
        if (provider->calls == 1) {
            tool_call(callback, "call_send", acecode::kSideChatSendToMainTool,
                      R"({"message":"改用 B 方案"})");
            done_with_tool_calls(callback);
            return;
        }
        event(callback, StreamEventType::Delta, "已经转告主会话。");
        event(callback, StreamEventType::Done);
    };
    std::vector<acecode::ToolCall> executed;
    auto tools = read_toolset(executed, "Sent to the main session.");
    tools.definitions.push_back({acecode::kSideChatSendToMainTool, "send", nlohmann::json{{"type", "object"}}});
    tools.can_send_to_main = true;
    acecode::SideChatCancellation cancellation;
    const auto result = acecode::run_side_chat(provider, main_context(), "告诉主会话改用 B", {},
                                               cancellation, {}, tools);
    EXPECT_EQ(result.response.status, SideQuestionStatus::Ok);
    EXPECT_EQ(result.response.answer, "已经转告主会话。");
    ASSERT_EQ(executed.size(), 1u);
    EXPECT_EQ(executed[0].function_name, acecode::kSideChatSendToMainTool);
    const auto& instruction = provider->requests[0][1].content;
    EXPECT_NE(instruction.find("only these read-only tools: file_read."), std::string::npos) << instruction;
    EXPECT_NE(instruction.find("unless you call send_to_main_session"), std::string::npos);
    EXPECT_NE(instruction.find("The user confirms each message"), std::string::npos);
    // 回归:用户在侧边对话里要「写个文件」,模型只回「这里只读,请去主会话再说一次」。
    // 做不了的事要主动交给主会话,而不是把用户推回去。
    EXPECT_NE(instruction.find("creating or editing files"), std::string::npos);
    EXPECT_NE(instruction.find("do not tell them to ask the main session themselves"),
              std::string::npos);
    EXPECT_EQ(provider->requests[1].back().content, "Sent to the main session.");
}

// 场景:侧边窗口回送「发到主会话」的作答。期望:send / cancel 两种合法;send 必须带
// 非空且不超限的正文;id 缺失或作答类型不认识一律报错。
TEST(SideChatProtocol, ParsesSendDecisions) {
    using nlohmann::json;
    auto send = acecode::web::parse_side_chat_send_decision(
        json{{"request_id", "r1"}, {"send_id", "s1"}, {"decision", "send"}, {"message", "改用 B"}});
    EXPECT_TRUE(send.error.empty());
    EXPECT_TRUE(send.send);
    EXPECT_EQ(send.message, "改用 B");
    auto cancel = acecode::web::parse_side_chat_send_decision(
        json{{"request_id", "r1"}, {"send_id", "s1"}, {"decision", "cancel"}});
    EXPECT_TRUE(cancel.error.empty());
    EXPECT_FALSE(cancel.send);
    for (const auto& invalid : {
             json{{"request_id", "r1"}, {"decision", "send"}, {"message", "x"}},
             json{{"request_id", "r1"}, {"send_id", "s1"}, {"decision", "maybe"}},
             json{{"request_id", "r1"}, {"send_id", "s1"}, {"decision", "send"}, {"message", " "}},
             json{{"request_id", "r1"}, {"send_id", "s1"}, {"decision", "send"},
                  {"message", std::string(acecode::kMaxSideQuestionBytes + 1, 'x')}},
             json::array()}) {
        EXPECT_FALSE(acecode::web::parse_side_chat_send_decision(invalid).error.empty()) << invalid.dump();
    }
}

// 场景:侧边模型的发送请求在等用户作答。期望:只认当前这一张卡片的作答(过期 id、
// 重复作答都不算);用户停止侧边对话或连接关闭时等待立刻结束且不发送。
// 回归:没有这道闸,用户来不及确认消息就已经进了主会话。
TEST(SideChatProtocol, SendGateWaitsForTheMatchingAnswerAndStopsOnCancel) {
    using namespace std::chrono_literals;
    {
        acecode::web::SideChatSendGate gate;
        std::atomic<bool> aborted{false};
        gate.open("s1");
        EXPECT_FALSE(gate.resolve("stale", true, "x"));
        auto waiting = std::async(std::launch::async, [&] { return gate.wait(aborted); });
        EXPECT_EQ(waiting.wait_for(30ms), std::future_status::timeout);
        EXPECT_TRUE(gate.resolve("s1", true, "改用 B"));
        EXPECT_FALSE(gate.resolve("s1", false, ""));
        ASSERT_EQ(waiting.wait_for(2s), std::future_status::ready);
        const auto decision = waiting.get();
        ASSERT_TRUE(decision.has_value());
        EXPECT_TRUE(decision->send);
        EXPECT_EQ(decision->message, "改用 B");
    }
    {
        acecode::web::SideChatSendGate gate;
        std::atomic<bool> aborted{false};
        gate.open("s1");
        auto waiting = std::async(std::launch::async, [&] { return gate.wait(aborted); });
        aborted.store(true);
        ASSERT_EQ(waiting.wait_for(2s), std::future_status::ready);
        EXPECT_FALSE(waiting.get().has_value());
    }
    {
        acecode::web::SideChatConnectionState connection;
        auto request = connection.start("r1");
        ASSERT_TRUE(request);
        request->send_gate.open("s1");
        acecode::web::SideChatSendDecision other;
        other.request_id = "other";
        other.send_id = "s1";
        other.send = true;
        other.message = "x";
        EXPECT_FALSE(connection.decide(other));
        auto waiting = std::async(std::launch::async, [&] {
            return request->send_gate.wait(request->cancellation.aborted);
        });
        connection.close();
        ASSERT_EQ(waiting.wait_for(2s), std::future_status::ready);
        EXPECT_FALSE(waiting.get().has_value());
    }
}

// 场景:送达结果回填给侧边模型。期望:三种送达各有明确说法(插入当前回合 / 开新一轮 /
// 排队),用户改写过要说明;送达失败是错误结果并带原因。
TEST(SideChatProtocol, SendResultTellsTheModelHowTheMessageWasDelivered) {
    using acecode::SideChatDelivery;
    const auto steered = acecode::web::side_chat_send_tool_result({SideChatDelivery::Steered, {}}, false);
    EXPECT_TRUE(steered.success);
    EXPECT_NE(steered.output.find("next step"), std::string::npos);
    const auto started = acecode::web::side_chat_send_tool_result({SideChatDelivery::Started, {}}, true);
    EXPECT_NE(started.output.find("new turn"), std::string::npos);
    EXPECT_NE(started.output.find("edited"), std::string::npos);
    const auto failed = acecode::web::side_chat_send_tool_result(
        {SideChatDelivery::Unavailable, "migration in progress"}, false);
    EXPECT_FALSE(failed.success);
    EXPECT_NE(failed.output.find("migration in progress"), std::string::npos);
}

TEST(SideChatProtocol, ParsesTextHistoryAndRejectsInjectedFieldsOrMalformedTypes) {
    using nlohmann::json;
    const json valid{{"request_id", "r1"}, {"session_id", "s1"}, {"question", "next"},
                     {"history", {{{"role", "user"}, {"content", "q"}},
                                  {{"role", "assistant"}, {"content", "a"}}}}};
    EXPECT_TRUE(acecode::web::parse_side_chat_start(valid).error.empty());
    for (auto invalid : {json(nullptr), json::array(), json{{"request_id", 5}}}) {
        EXPECT_FALSE(acecode::web::parse_side_chat_start(invalid).error.empty());
    }
    auto tool_history = valid;
    tool_history["history"][1]["tool_calls"] = json::array();
    EXPECT_FALSE(acecode::web::parse_side_chat_start(tool_history).error.empty());
    auto oversized = valid;
    oversized["request_id"] = std::string(129, 'x');
    EXPECT_FALSE(acecode::web::parse_side_chat_start(oversized).error.empty());
}

TEST(SideChatProtocol, RichInputUsesDescriptorsAndRejectsResolvedPathsAndWorktreeIntent) {
    using nlohmann::json;
    const json input{{"text", ""}, {"attachments", {{{"id", "image-1"}}}}};
    json payload{{"request_id", "r"}, {"session_id", "s"}, {"question", ""},
                 {"input", input}, {"model_name", "vision"}, {"reasoning_effort", "high"},
                 {"history", {{{"role", "user"}, {"content", ""}, {"input", input}},
                              {{"role", "assistant"}, {"content", "a picture"}}}}};
    auto parsed = acecode::web::parse_side_chat_start(payload);
    ASSERT_TRUE(parsed.error.empty()) << parsed.error;
    EXPECT_EQ(parsed.options.model_name, "vision");
    EXPECT_EQ(parsed.options.reasoning_effort, "high");
    ASSERT_EQ(parsed.history_inputs.size(), 2u);
    EXPECT_EQ(parsed.history_inputs[0], input);
    for (const auto* key : {"content_parts", "worktree", "metadata"}) {
        auto invalid = payload;
        invalid["input"][key] = json::object();
        EXPECT_FALSE(acecode::web::parse_side_chat_start(invalid).error.empty());
    }
    payload["history"][1]["input"] = input;
    EXPECT_FALSE(acecode::web::parse_side_chat_start(payload).error.empty());
}

TEST(SideChat, RichHistoryAndImageOnlyInputReachAnIndependentProvider) {
    auto main = std::make_shared<SideStreamProvider>();
    auto side = std::make_shared<SideStreamProvider>();
    side->emit = [](const auto& callback, auto*) { event(callback, acecode::StreamEventType::Delta, "answer"); event(callback, acecode::StreamEventType::Done); };
    acecode::agent::SideQuestionService service([main] { return main; });
    service.publish(main_context());
    acecode::SideChatInputOptions input;
    input.provider_override = side;
    input.prepared_input = true;
    input.content_parts = nlohmann::json::array({{{"type", "image"}, {"attachment", {{"id", "new-image"}}}}});
    acecode::SideChatMessage previous{"user", "previous"};
    previous.content_parts = nlohmann::json::array({{{"type", "image"}, {"attachment", {{"id", "old-image"}}}}});
    acecode::SideChatCancellation cancellation;
    const auto result = service.stream("", {previous, {"assistant", "old answer"}}, cancellation, {}, {}, {}, input);
    ASSERT_EQ(result.response.status, acecode::SideQuestionStatus::Ok);
    EXPECT_EQ(main->calls, 0);
    EXPECT_EQ(side->calls, 1);
    ASSERT_GE(side->received.size(), 3u);
    EXPECT_EQ(side->received.back().content_parts, input.content_parts);
    EXPECT_EQ(side->received[side->received.size() - 3].content_parts, previous.content_parts);
}

TEST(SideChatProtocol, ConnectionAllowsOnlyOneActiveRequestAndStopsOnlyMatchingId) {
    acecode::web::SideChatConnectionState connection;
    auto first = connection.start("first");
    ASSERT_TRUE(first);
    EXPECT_FALSE(connection.start("second"));
    connection.stop("other");
    EXPECT_FALSE(first->cancellation.aborted.load());
    connection.stop("first");
    EXPECT_TRUE(first->cancellation.aborted.load());
    EXPECT_FALSE(connection.start("second"));
    int sent = 0;
    EXPECT_TRUE(connection.deliver(first, true, [&] { ++sent; }));
    auto second = connection.start("second");
    EXPECT_TRUE(second);
    EXPECT_FALSE(connection.deliver(first, true, [&] { ++sent; }));
    EXPECT_EQ(sent, 1);
}

TEST(SideChatProtocol, ReusedRequestIdDoesNotAcceptOldCallbackOrReleaseNewRequest) {
    acecode::web::SideChatConnectionState connection;
    auto old_request = connection.start("same-id");
    ASSERT_TRUE(connection.deliver(old_request, true, {}));
    auto new_request = connection.start("same-id");
    ASSERT_TRUE(new_request);
    EXPECT_FALSE(connection.deliver(old_request, false, [] { ADD_FAILURE(); }));
    EXPECT_FALSE(connection.deliver(old_request, true, [] { ADD_FAILURE(); }));
    EXPECT_FALSE(connection.start("another"));
    EXPECT_TRUE(connection.deliver(new_request, true, {}));
}

TEST(SideChatProtocol, DisconnectCancelsWorkerAndRejectsEveryLateDelivery) {
    acecode::web::SideChatConnectionState connection;
    auto request = connection.start("request");
    auto provider = std::make_shared<SideStreamProvider>();
    std::promise<void> waiting;
    provider->emit = [&](const auto& callback, auto* abort) {
        event(callback, StreamEventType::Delta, "partial");
        waiting.set_value();
        EXPECT_TRUE(provider->wait_for_retry(std::chrono::seconds(30), abort));
    };
    auto worker = std::async(std::launch::async, [&] {
        return acecode::run_side_chat(provider, main_context(), "q", {}, request->cancellation,
            [&](const auto&, bool) { connection.deliver(request, false, {}); });
    });
    const auto started = waiting.get_future().wait_for(std::chrono::seconds(2));
    if (started != std::future_status::ready) connection.close();
    ASSERT_EQ(started, std::future_status::ready);
    connection.close();
    EXPECT_EQ(worker.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_TRUE(worker.get().cancelled);
    EXPECT_FALSE(connection.start("new-request"));
    EXPECT_FALSE(connection.deliver(request, false, [] { ADD_FAILURE(); }));
    EXPECT_FALSE(connection.deliver(request, true, [] { ADD_FAILURE(); }));
    acecode::web::SideChatConnectionState replacement;
    EXPECT_TRUE(replacement.start("request"));
    EXPECT_FALSE(replacement.deliver(request, true, [] { ADD_FAILURE(); }));
}

TEST(SideChatProtocol, ConcurrentStartsHaveOneOwnerAndCloseWaitsForCurrentDelivery) {
    acecode::web::SideChatConnectionState connection;
    auto claim_one = std::async(std::launch::async, [&] { return connection.start("one"); });
    auto claim_two = std::async(std::launch::async, [&] { return connection.start("two"); });
    auto one = claim_one.get();
    auto two = claim_two.get();
    ASSERT_NE(static_cast<bool>(one), static_cast<bool>(two));
    auto active = one ? one : two;
    std::promise<void> sending;
    std::promise<void> release;
    auto released = release.get_future();
    auto delivery = std::async(std::launch::async, [&] {
        return connection.deliver(active, false, [&] {
            sending.set_value();
            EXPECT_EQ(released.wait_for(std::chrono::seconds(2)), std::future_status::ready);
        });
    });
    const auto started = sending.get_future().wait_for(std::chrono::seconds(2));
    if (started != std::future_status::ready) release.set_value();
    ASSERT_EQ(started, std::future_status::ready);
    auto close = std::async(std::launch::async, [&] { connection.close(); });
    EXPECT_EQ(close.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
    release.set_value();
    EXPECT_TRUE(delivery.get());
    close.get();
    EXPECT_TRUE(active->cancellation.aborted.load());
    EXPECT_FALSE(connection.deliver(active, true, [] { ADD_FAILURE(); }));
}

} // namespace
