#pragma once

// IM 平台传输层的统一接口(add-desktop-im-channels D3)。
//
// 传输层只负责“和某个 IM 平台说话”:连接、收消息、发文字/文件、下载附件。
// 它不认识 ACECode 会话;会话绑定、命令、授权都在 host/channels/core。
// 平台差异(QQ 被动回复额度、Telegram 限速与 HTML 格式)全部收在各自实现内部,
// 核心只看 Capabilities 决定如何分段与是否按回合合并。

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace acecode::im {

enum class ChatKind { Private, Group };

// 一个 IM 会话的位置。群聊按“群 + 发言人”区分(QQ 的群成员身份按群隔离)。
struct Address {
    std::string platform;  // "qq" / "telegram" / 插件平台名
    std::string account;   // QQ AppID / Telegram 机器人 id / 插件平台登录的本人账号
    ChatKind kind = ChatKind::Private;
    std::string chat;      // 私聊:对方 id;群聊:群 id
    std::string sender;    // 发言人 id(私聊时与 chat 相同)
    std::string thread;    // Telegram 话题 id,仅用于回复定位,不参与会话键

    // 结构化会话键(JSON 数组字符串),用于绑定、回执和授权记录。
    std::string key() const;
    nlohmann::json to_json() const;
    static Address from_json(const nlohmann::json& value);
    bool valid() const;
};

enum class AttachmentKind { Image, File, Voice, Video, Sticker, Other };

struct Attachment {
    AttachmentKind kind = AttachmentKind::Other;
    std::string name;
    std::string mime_type;
    std::uint64_t size = 0;    // 0 = 平台没有给出
    std::string remote_ref;    // QQ 附件 url / Telegram file_id
    std::string transcript;    // 平台给出的语音识别文字(QQ asr_refer_text)
};

struct Inbound {
    Address address;
    std::string message_id;
    std::string text;           // 已去掉 @机器人 的前缀
    bool mentioned = false;     // 群聊里是否点名机器人;私聊恒为 true
    std::string quote_text;     // 被引用消息的文字(可空)
    std::string sender_name;    // 展示名(可空),只用于设置页的待批准请求
    std::string start_code;     // Telegram `/start <码>` 的参数(机主绑定码)
    std::string chat_name;      // 群名(可空),群聊代答的汇总与会话标题用
    bool from_self = false;     // 用户本人账号发出的消息(本人账号模型的插件平台)
    std::int64_t timestamp_ms = 0;  // 平台给出的发送时间;0 = 未知
    std::vector<Attachment> attachments;
    nlohmann::json reply_context = nlohmann::json::object();  // 平台私有的回复定位信息
    // 卡片按钮按下时的来源 {card_id, action_id}(外部平台插件);text 是按钮预填的命令。
    // 不是对象 = 用户自己打的字。
    nlohmann::json card_action;
};

enum class LinkState { Stopped, Connecting, Connected, Retrying, Failed };

const char* link_state_name(LinkState state);

struct TransportStatus {
    LinkState state = LinkState::Stopped;
    std::string detail;          // 给用户看的原因;绝不含凭据
    bool retry_stopped = false;  // 致命错误后不再自动重试,等用户处理
    std::string account;         // 平台账号 id(QQ AppID / Telegram 机器人 id)
    std::string display_name;    // 机器人名称(可空)
    nlohmann::json extra = nlohmann::json::object();  // 平台附加信息(用户名、隐私模式、webhook…)
};

struct Capabilities {
    std::size_t max_text_units = 4000;   // 单条文本上限
    bool count_utf16 = false;            // true:按 UTF-16 单位计数(Telegram)
    bool batch_turn_output = false;      // true:同一回合的助手文本先合并再发(QQ)
    bool supports_typing = false;
    std::uint64_t max_upload_bytes = 0;
    std::uint64_t max_download_bytes = 0;
    // 富消息(外部平台插件按需声明,内置平台都没有;docs/channel-platform-plugin.md「Rich messages」)。
    bool text_stream = false;                 // 助手回复边写边推草稿,写完再发一次定稿
    std::size_t stream_interval_ms = 300;     // 同一条流两片之间的最短间隔
    std::vector<std::string> card_types;      // 能画的卡片类型;其余类型发卡片的兜底文字
    bool commands = false;                    // 初始化后接收命令表
    std::size_t max_image_base64_bytes = 0;   // 插件能收的图片上限(base64 后);0 = 只看全局设置
    bool session_id_tag = false;              // send_text 的正文末尾带 <session_id> 标签

    bool supports_card(const std::string& type) const;
    bool has_cards() const { return !card_types.empty(); }
};

// 单选和多选类型需要显式声明。旧插件的 cards:true 继续使用通用 question。
inline constexpr const char* kQuestionSingle = "question_single";
inline constexpr const char* kQuestionMulti = "question_multi";
inline bool is_split_question_card(const std::string& type) {
    return type == kQuestionSingle || type == kQuestionMulti;
}

const std::vector<std::string>& known_card_types();

enum class SendOutcome {
    Sent,     // 平台确认送达
    Held,     // 暂存,等对方下一条消息时补发(QQ 主动消息被拒)
    Failed,   // 平台明确拒绝或参数无效;不会重发
};

struct SendResult {
    SendOutcome outcome = SendOutcome::Failed;
    std::string error;
    bool ok() const { return outcome != SendOutcome::Failed; }
};

struct TransportCallbacks {
    // 在传输层自己的线程上调用;实现必须尽快返回(核心只入队)。
    std::function<void(Inbound)> on_inbound;
    std::function<void(const TransportStatus&)> on_status;
};

class Transport {
public:
    virtual ~Transport() = default;
    virtual std::string platform() const = 0;
    virtual Capabilities capabilities() const = 0;
    // 非阻塞:启动内部线程后立即返回。重复调用无副作用。
    virtual void start(TransportCallbacks callbacks) = 0;
    // start() 之前调用:这次连接是用户在设置页打开通道(true)还是启动时自动恢复(false)。
    // 外部平台插件据此决定是否重建连接;内置平台不关心。
    virtual void set_user_initiated(bool user_initiated) { (void)user_initiated; }
    // 阻塞直到内部线程全部退出;之后不再回调。
    virtual void stop() = 0;
    virtual TransportStatus status() const = 0;
    // 主动解除绑定后，丢弃该聊天中留待下次入站时补发的消息。
    virtual void discard_held(const Address& to) { (void)to; }
    // text 为 Markdown;由实现按平台格式化。reply_context 来自触发本回合的入站消息。
    virtual SendResult send_text(const Address& to, const std::string& text,
                                 const nlohmann::json& reply_context) = 0;
    virtual SendResult send_file(const Address& to, const std::filesystem::path& path,
                                 const std::string& name, const std::string& mime_type,
                                 const nlohmann::json& reply_context) = 0;
    // 一条流式回复的定稿(stream_id 非空);默认与普通文本相同。
    virtual SendResult send_stream_final(const Address& to, const std::string& text,
                                         const nlohmann::json& reply_context, const std::string& stream_id) {
        (void)stream_id;
        return send_text(to, text, reply_context);
    }
    // 流式草稿(单向通知,不等应答)。params 是协议里除 address 外的字段。只在声明 text_stream 时调用。
    virtual void stream_delta(const Address& to, const nlohmann::json& params) { (void)to; (void)params; }
    virtual void stream_discard(const Address& to, const nlohmann::json& params) { (void)to; (void)params; }
    // 卡片与卡片状态变化。只在声明支持该类型时调用。
    virtual SendResult send_card(const Address& to, const nlohmann::json& card, const nlohmann::json& reply_context) {
        (void)to; (void)card; (void)reply_context;
        return {SendOutcome::Failed, "unsupported"};
    }
    virtual SendResult update_card(const Address& to, const nlohmann::json& update) {
        (void)to; (void)update;
        return {SendOutcome::Failed, "unsupported"};
    }
    virtual void set_typing(const Address& to, bool on) { (void)to; (void)on; }
    // 当前的 IM 命令表(输入框打 / 的补全)。任意线程可重复调用,内容没变时什么都不做;
    // 不做补全的平台忽略。
    virtual void set_commands(const nlohmann::json& commands) { (void)commands; }
    // 把入站附件下载到 dest(完整文件路径)。超出平台或本地上限时返回 false。
    virtual bool download(const Attachment& attachment, const std::filesystem::path& dest,
                          std::string* error) = 0;
    // 平台专属操作(如 Telegram 的 remove_webhook)。未知操作抛 std::runtime_error。
    virtual nlohmann::json action(const std::string& name, const nlohmann::json& args) {
        (void)args;
        throw std::runtime_error("Unsupported channel action: " + name);
    }
};

} // namespace acecode::im
