#pragma once

#include "session/session_client.hpp"
#include "llm/tool_result.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

namespace acecode {

constexpr std::size_t kMaxSideChatHistoryMessages = 200;
constexpr std::size_t kMaxSideChatHistoryBytes = 256 * 1024;
// 侧边对话的只读工具循环上限:工具轮数、每轮调用数、单个结果回填给模型的字节数,
// 以及模型把调用写成正文后最多纠正几次。超出轮数时回填「已达上限」再给一轮作答。
constexpr int kMaxSideChatToolRounds = 8;
constexpr std::size_t kMaxSideChatToolCallsPerRound = 8;
constexpr std::size_t kMaxSideChatToolOutputBytes = 64 * 1024;
constexpr int kMaxSideChatTextToolCallCorrections = 2;
// 模型的一步既没有正文也没有工具调用(空回复)时自动重试的次数,与主会话一致。
constexpr int kMaxSideChatEmptyReplyRetries = 2;

struct SideChatMessage {
    std::string role;
    std::string content;
    nlohmann::json content_parts;
};

// 侧边对话正在重试的说明,只给界面显示:没有它,模型服务出故障时窗口只会一直转圈。
struct SideChatRetryNotice {
    enum class Reason { Unavailable, RateLimited, EmptyReply };
    Reason reason = Reason::Unavailable;
    bool waiting = false;   // true:等 delay_ms 之后再发起;false:已经重新发起
    int attempt = 0;        // 第几次重试,从 1 开始
    int max_attempts = -1;  // 小于 0 表示不限次数
    int delay_ms = 0;
};
using SideChatRetryCallback = std::function<void(const SideChatRetryNotice&)>;

struct SideChatInputOptions {
    nlohmann::json content_parts;
    bool prepared_input = false;
    std::string model_name;
    std::optional<std::string> reasoning_effort;
    // Shared with this request's stream/cancellation only; never installed in the main binding.
    std::shared_ptr<LlmProvider> provider_override;
    // Owned policy supplied by the guest entry point; never taken from user JSON.
    std::function<bool(const std::string&)> extra_read_denied;
    // Owned session routing hint supplied by the host.
    std::string conversation_key;
    // Optional progress hook. The stream callback's reset (or any new output) ends the notice.
    SideChatRetryCallback on_retry;
};

// 侧边对话把消息发到主会话的工具(对齐 Claude 侧边会话的 SendMessage to parent)。
// 只在调用方提供发送通道时出现(Web 侧边对话);名字不参与「工具重写」。
inline constexpr const char* kSideChatSendToMainTool = "send_to_main_session";

// 发送通道:实现负责先让用户在侧边窗口确认(可改写内容),再按主会话状态送达;
// 返回值原样回填给模型。call 是模型的这次调用,界面据 call.id 把确认卡片挂到工具行上。
using SideChatMainSessionSender =
    std::function<ToolResult(const ToolCall& call, const std::string& message,
                             const std::atomic<bool>* abort_flag)>;

// 侧边对话可用的工具:只读内置工具,外加可选的「发到主会话」。definitions 是发给
// 模型的工具表(模型侧名);execute 收到模型原样给出的调用,由提供方负责白名单、
// 权限规则与路径校验(AgentLoop::side_chat_toolset)。为空 = 不带工具,模型请求
// 工具即失败。
struct SideChatToolset {
    std::vector<ToolDef> definitions;
    std::function<ToolResult(const ToolCall& call, const std::atomic<bool>* abort_flag)> execute;
    // 模型侧名 → 原生名,只用于界面展示;为空时原样使用模型侧名。
    std::function<std::string(const std::string& model_name)> native_name;
    // definitions 里含 kSideChatSendToMainTool。
    bool can_send_to_main = false;
    bool enabled() const { return !definitions.empty() && static_cast<bool>(execute); }
};

// 一次工具调用的进度:先 running,执行完 success / error。target 是路径、
// 搜索模式之类的简短参数,只给界面展示。
struct SideChatToolEvent {
    std::string call_id;
    std::string name;
    std::string target;
    std::string status;
};
using SideChatToolCallback = std::function<void(const SideChatToolEvent&)>;

inline constexpr const char* kSideChatEmptyResponseCode = "SIDE_CHAT_EMPTY_RESPONSE";

struct SideChatResult {
    SideQuestionResult response;
    bool cancelled = false;
    std::string code;
};

// This cancellation belongs only to one detached request. Waking the provider
// also interrupts its retry backoff; it never sets the main AgentLoop abort.
class SideChatCancellation {
public:
    void cancel();
    void bind_provider(const std::shared_ptr<LlmProvider>& provider);
    std::atomic<bool> aborted{false};

private:
    std::mutex mutex_;
    std::weak_ptr<LlmProvider> provider_;
};

// reset=true discards the provisional text of the current model step (an
// upstream retry, or a step that wrote a tool call as plain text). Text that
// preceded the step's last tool call stays.
using SideChatStreamCallback = std::function<void(const std::string& delta, bool reset)>;

std::string validate_side_chat_history(const std::vector<SideChatMessage>& history);

// 服务端自己保管追问历史的入口(共享任务的访客提问)用它记下一轮问答:超出条数或总字节数
// 时丢掉最早的整轮,记完的历史一定能通过上面的校验。空白的问或答不记:校验不接受空消息,
// 记进去一条,这份历史之后的每次提问都会被拒绝。
void remember_side_chat_exchange(std::vector<SideChatMessage>& history, std::string question,
                                 std::string answer, std::size_t max_messages);

// One-line prefix for a one-turn answer listing the read-only tools it used,
// e.g. "(read-only tools: file_read src/a.cpp; grep TODO)\n"; empty if none.
std::string side_question_tools_note(const SideQuestionResult& result);

// With an enabled toolset the model may call the read-only tools; results are
// fed back and the model continues until it answers in text. answer is the
// visible text of every step, separated by blank lines.
SideChatResult run_side_chat(
    std::shared_ptr<LlmProvider> provider,
    std::vector<ChatMessage> context,
    const std::string& question,
    const std::vector<SideChatMessage>& history,
    SideChatCancellation& cancellation,
    const SideChatStreamCallback& callback,
    const SideChatToolset& tools = {},
    const SideChatToolCallback& on_tool = {},
    const SideChatInputOptions& input = {});

} // namespace acecode
