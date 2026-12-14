#pragma once

#include "session_trajectory.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

// model_request 记录的增量编码与还原。
//
// 每次模型请求都带着整份对话历史和工具表。原样逐次落盘时,会话每走一步就把
// 全部历史重写一遍,文件体积按步数的平方涨(实测单个会话 6.4 GB,其中 99% 是
// 重复的历史)。这里把同一份内容只写一次:
//   - messages_base:开头有多少条消息与文件里上一条 model_request 完全相同,
//     这些消息不再写;messages_base_seq 是那条记录的 sequence,读取时用来核对。
//   - messages:其余消息。第一次出现的写全文并带 "_h"(内容哈希);本文件里
//     写过全文的,只写哈希字符串。
//   - tools_hash / tools:工具表同理,第一次出现写全文,之后只留哈希。
// 没有 request_encoding 字段的是旧格式(messages / tools 是全量),照常能读。
namespace acecode {

constexpr int kTrajectoryRequestEncoding = 2;
constexpr const char* kTrajectoryRequestType = "model_request";
constexpr const char* kTrajectoryMessageHashKey = "_h";
// 兜底上限:轨迹文件超过这个大小后,model_request 不再写消息与工具表,只留
// 条数。增量编码下正常会话到不了这里;这是保证体积有界的最后一道闸。
constexpr std::uint64_t kTrajectoryRequestBodyLimitBytes = 256ull * 1024 * 1024;

// 写入端状态。只在本进程写过、且确认落盘的内容才会被引用,所以进程重启、
// 换会话、落盘失败之后 reset() 即可:下一条请求自然写成全量。
class TrajectoryRequestEncoder {
public:
    struct Prepared {
        nlohmann::json payload;
        std::vector<std::string> request_hashes;
        std::vector<std::string> new_message_hashes;
        std::string tools_hash;
    };

    // head 是 messages / tools 以外的字段;messages 的每个元素是一条消息序列化后的
    // JSON 对象文本;tools 是工具表序列化后的 JSON 数组文本(可为空)。
    Prepared prepare(nlohmann::json head,
                     const std::vector<std::string>& messages,
                     const std::string& tools) const;

    // 只有记录确实落盘后才调用;sequence 是这条记录的 sequence。
    void commit(Prepared&& prepared, std::uint64_t sequence);
    void reset();

    // 超过体积上限时的记录:不带消息与工具表,读取端按「内容不完整」处理。
    static nlohmann::json omitted(nlohmann::json head, std::size_t messages_total);

private:
    std::unordered_set<std::string> seen_messages_;
    std::unordered_set<std::string> seen_tools_;
    std::vector<std::string> previous_request_;
    std::uint64_t previous_sequence_ = 0;
};

// 读取端状态:按文件顺序 observe 每条记录,随时可以把最近一条 model_request
// 还原成全量。消息体用共享指针持有,同一条消息被多次请求引用时不复制。
class TrajectoryRequestHydrator {
public:
    using Json = std::shared_ptr<const nlohmann::json>;

    struct Snapshot {
        std::vector<Json> messages;
        Json tools;
        std::size_t messages_total = 0;
        bool incomplete = false;
    };

    // prompt_only:只保留 system / developer 消息的正文,其余消息只占位置。
    // 轨迹页面每次取一页都要把文件从头扫一遍,而它只用系统提示和工具表;不这样做
    // 就得把整个文件的消息正文都留在内存里。这种模式下 current() 只能交给
    // prompt_only() 用,不能拿去还原全量。
    explicit TrajectoryRequestHydrator(bool prompt_only = false)
        : prompt_only_(prompt_only) {}

    static bool is_request(const SessionTrajectoryRecord& record);
    static bool is_encoded(const nlohmann::json& payload);

    // 非 model_request 记录直接忽略。consume 把 record.payload 里的消息与工具表
    // 取走(几个 GB 的旧文件逐条复制太慢),之后用 hydrate 填回;observe 不动原记录。
    void consume(SessionTrajectoryRecord& record);
    void observe(const SessionTrajectoryRecord& record);

    // 最近一次 consume / observe 的 model_request 的全量内容。
    const Snapshot& current() const { return current_; }

    // 只保留 system / developer 角色的消息(轨迹页面只用这些);其余消息只体现
    // 在 messages_total 里。
    static Snapshot prompt_only(const Snapshot& snapshot);

    // 把 payload 换成旧格式的全量形式:去掉编码字段,填回 messages / tools。
    static nlohmann::json hydrate(nlohmann::json payload,
                                  const Snapshot& snapshot);

    // 只去掉编码字段(重新编码之前用)。
    static nlohmann::json strip_encoding(nlohmann::json payload);

private:
    Json store(nlohmann::json message) const;

    std::unordered_map<std::string, Json> messages_;
    std::unordered_map<std::string, Json> tools_;
    Snapshot current_;
    std::uint64_t current_sequence_ = 0;
    bool prompt_only_ = false;
};

std::string trajectory_content_hash(const std::string& text);

} // namespace acecode
