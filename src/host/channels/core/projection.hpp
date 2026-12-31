#pragma once

// 一个绑定的出站投影(design D8):订阅绑定会话的事件,把最终助手文本、会话产生的
// 附件、权限请求、提问发到对应 IM 会话;发送经 RemoteControlHub 的有界 FIFO 串行执行,
// 失败/丢弃计数供设置页显示。
//
// - 平台声明 batch_turn_output(QQ)时,同一回合的助手文本先缓存,回合结束或要发权限
//   请求/提问/文件时合并发出,以节省被动回复额度。
// - 回复引用:用户消息若来自 IM(metadata.channel.reply_context),本回合输出就引用它;
//   Desktop 里输入的消息没有引用(QQ 上表现为主动消息)。
// - 平台支持“正在输入”时,会话忙碌期间保持该状态。
// - 全局设置 channels.verbose(IM 里的 /verbose)关着时每轮只发最后一条回复:每一步的正文先留着
//   (held_),这一步没有调用工具才是答复。停下来等人(权限请求、提问)时先把这一步的正文发出去,
//   否则对方看不到前因后果;附件、权限请求、提问、提示和出错说明不受它影响。
// - 富消息(插件平台声明了才有):助手回复边写边推草稿(stream_delta),写完以带 stream_id 的
//   定稿收尾;权限请求、提问、「下一步」与各种提示做成卡片,没有卡片能力的平台收到卡片的
//   兜底文字,与以前逐字相同。本投影发出的卡片记在卡片簿里,按钮按下时据此判断是否已失效。

#include "channels/core/cards.hpp"
#include "channels/core/figure_renderer.hpp"
#include "channels/core/store.hpp"
#include "im/transport.hpp"
#include "remote_control/channel_question_bridge.hpp"
#include "remote_control/remote_control_hub.hpp"
#include "session/session_client.hpp"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace acecode::channels::core {

// 线程安全地持有当前传输层;开关、改凭据时整体替换。
class TransportSlot {
public:
    std::shared_ptr<im::Transport> get() const;
    void set(std::shared_ptr<im::Transport> transport);

private:
    mutable std::mutex mu_;
    std::shared_ptr<im::Transport> transport_;
};

// 图片消息用到的两样:把 visual / mermaid 画成 PNG(为空时这类图退回占位文字),
// 以及全局的 base64 大小上限(为空时用默认 300 KB)。
struct ImageServices {
    FigureRenderFn render_figure;
    std::function<std::size_t()> max_base64_bytes;
};

// 插件声明了 session_id_tag 时,在发给 send_text 的正文末尾另起一段加 <session_id>…</session_id>;
// 没声明、正文或会话 id 为空时原样返回。
std::string with_session_tag(const im::Capabilities& caps, const std::string& text, const std::string& session_id);

struct ProjectionDeps {
    SessionClient* sessions = nullptr;
    std::shared_ptr<TransportSlot> transport;
    std::function<std::vector<nlohmann::json>(const std::string&)> pending_permissions;
    ImageServices images;
    // true = 每一步的回复都发。在会话事件回调里调用,不能等锁;为空时每一步都发。
    std::function<bool()> verbose;
};

class Projection : public std::enable_shared_from_this<Projection> {
public:
    Projection(BindingRecord record, ProjectionDeps deps);
    ~Projection();
    Projection(const Projection&) = delete;
    Projection& operator=(const Projection&) = delete;

    void start();
    // 主动解除绑定时丢弃暂存的回复，其他关闭路径照常排空发送队列。
    enum class StopMode { Drain, DiscardPending };
    void stop(StopMode mode = StopMode::Drain);
    // 换绑时会话仍在执行:之后不再转发内容,只在回合结束时、以及第一次停下等确认时各提示一次
    // (title 是提示里的会话名)。
    void move_to_background(std::string title);
    // 已发出结束提示的时刻;还没结束为空。
    std::optional<std::chrono::steady_clock::time_point> background_finished_at() const;

    const BindingRecord& record() const { return record_; }
    // 命令回复等:按 reply_context 引用触发它的消息,走同一个有序队列。
    void say(const std::string& text, const nlohmann::json& reply_context);
    // 命令回复的卡片(由 Conversations 记进它自己的卡片簿);没有卡片能力的平台发兜底文字。
    // 卡片状态变化(update_card)同样走这个队列。
    void say_card(const nlohmann::json& card, const nlohmann::json& reply_context);
    void update_card(const nlohmann::json& card, const std::string& state, const std::string& text);
    // 按钮所在的卡片是不是本投影发的、现在还有效。
    enum class CardCheck { Unknown, Valid, Stale };
    CardCheck check_card(const std::string& card_id);
    // 一次性取走权限请求;不存在或已关闭返回 false。
    bool take_permission(const std::string& request_id);
    std::vector<std::string> pending_permission_ids() const;
    std::vector<std::string> pending_question_texts();

    // AskUserQuestion 的 /aq 与插话处理需要在锁内驱动问题状态机。
    template <typename Fn>
    auto with_questions(Fn&& fn) -> decltype(fn(std::declval<rc::ChannelQuestionBridge&>())) {
        std::lock_guard<std::recursive_mutex> lock(mu_);
        return fn(questions_);
    }
    void emit_question_action(const rc::ChannelQuestionAction& action);

    // 内置命令(/lsp、/goal 等)的结果以会话系统消息发出,且在调用线程上同步投递:
    // 执行 run 期间本线程收到的系统消息被收集返回,不进出站队列。
    std::vector<std::string> capture_system_messages(const std::function<void()>& run);
    // 异步完成的命令(/compact、/memory flush):之后第一条代码在 codes 里的系统通知转发到 IM,
    // 映射值非空时用它代替通知原文;转发一次即失效,deadline 之后也失效。
    void relay_next_notice(std::map<std::string, std::string> codes, std::chrono::steady_clock::time_point deadline);

    rc::RemoteControlStats stats() const { return hub_.stats(); }

private:
    enum class TextKind { Assistant, Notice };
    void on_event(const SessionEvent& event);
    void background_event_locked(const SessionEvent& event);
    void enqueue_text_locked(const std::string& text, const nlohmann::json& reply_context,
                             TextKind kind = TextKind::Notice, bool error = false);
    // tag 非空时记进卡片簿(成批关闭用)。
    void enqueue_card_locked(const nlohmann::json& card, const nlohmann::json& reply_context, const std::string& tag);
    // fallback 是没有卡片能力的平台收到的文字(可空)。
    void update_cards_locked(const std::vector<CardBook::Entry>& entries, const std::string& state,
                             const std::string& text, const std::string& fallback = {});
    im::Capabilities capabilities() const;
    // 流式草稿(projection_stream.cpp)。
    void stream_token_locked(const std::string& text);
    // 有草稿时把 text 作为它的定稿入队并返回 true。
    bool finish_stream_locked(const std::string& text);
    void discard_stream_locked(const std::string& reason);
    bool assistant_event_locked(const SessionEvent& event);
    // 助手消息的正文:定稿草稿、图文拆分或按回合合并都在这里。
    void send_reply_locked(const std::string& content, const std::string& text);
    void send_plain_locked(const std::string& text);
    // 只发最后一条(channels.verbose 关着)。
    bool final_only() const;
    // 发出留着的正文;没有就什么都不做。
    void release_held_locked();
    // 仅当它是正在进行的这一步写的才发(这一步停下来等人,或者以 task_complete 结束)。
    void release_current_step_locked();
    // 转后台、停止时:已经是答复的发出去,只是过程的丢掉。
    void settle_held_locked();
    // 步骤边界与工具调用决定留着的正文是过程还是答复。
    void track_step_locked(const SessionEvent& event);
    // 按正文顺序将文字与图片入队。没有图时返回 false，沿用普通回复路径。
    bool enqueue_figure_reply_locked(const std::string& content);
    void flush_locked();
    void permission_locked(const nlohmann::json& request);
    void system_message_locked(const nlohmann::json& payload);
    void set_typing(bool on);

    BindingRecord record_;
    ProjectionDeps deps_;
    rc::RemoteControlHub hub_;
    rc::ChannelQuestionBridge questions_;
    SessionClient::SubscriptionId subscription_ = 0;
    mutable std::recursive_mutex mu_;
    bool started_ = false;
    bool closed_ = false;
    nlohmann::json reply_context_ = nlohmann::json::object();
    std::string batch_;
    std::map<std::string, nlohmann::json> permissions_;
    std::set<std::string> closed_permissions_;
    std::vector<std::string> closed_order_;
    std::set<std::string> sent_attachments_;
    std::thread::id capture_thread_;
    std::vector<std::string> captured_;
    std::map<std::string, std::string> relay_codes_;
    std::chrono::steady_clock::time_point relay_deadline_{};
    bool background_ = false;
    bool background_waiting_noted_ = false;
    CardBook cards_;
    struct Stream {
        std::string id;
        std::string raw;      // 收到的全部片段
        std::string emitted;  // 已入队的可见文本
        std::size_t emitted_codepoints = 0;
        bool diverged = false;  // 可见文本不再以已发出的部分开头:不再推片段,等定稿
    };
    std::optional<Stream> stream_;
    struct Held {
        std::string content;        // 消息原文(图要按原文拆)
        std::string text;           // 没有图片能力的平台收到的文字
        bool current_step = true;   // 写出它的那一步还在进行
        bool used_tools = false;    // 那一步调用了工具(或要重来):它只是过程
    };
    std::optional<Held> held_;
    std::string background_title_;
    std::optional<std::chrono::steady_clock::time_point> background_finished_at_;
};

} // namespace acecode::channels::core
