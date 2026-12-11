#pragma once

// 消息通道(host/channels)每个绑定会话一份的出站有界队列。
//
// 投影把要发往 IM 的消息(助手文本、文件、权限请求、提问)交给 notify_outbound,
// 立即返回;Hub 自有 worker 线程按入队顺序串行调 OutboundSender 投递,投递阻塞
// 或失败都不影响 agent / UI 线程。队列满时丢最旧的并计数。
//
// 线程模型:enable / disable / drain_outbound 由通道宿主调用;notify_outbound
// 可来自任意线程(会话事件回调);OutboundSender::send 只在 hub 的 worker 线程上。
// 所有共享状态由单一 mu_ 保护;send 在锁外调用。

#include <nlohmann/json.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include "utils/joining_thread.hpp"

namespace acecode::rc {

struct OutboundMessage {
    std::string type;        // "assistant_message"、"file" 等,由发送方解释
    std::string session_id;  // 由 hub 填为 enable 时的会话
    std::string text;
    std::string in_reply_to; // 平台相关的回复上下文(引用 id 或 JSON)
    std::int64_t timestamp_ms = 0;
    std::uint64_t seq = 0;   // hub 内单调递增
    nlohmann::json attachment; // Optional structured channel file delivery.
    // 卡片、流式片段等结构化内容,由发送方解释。
    nlohmann::json payload;
};

// 流式草稿片段(type == kStreamDeltaType,payload 带 stream_id、interval_ms):
//   - 入队时与队尾同一条流的片段合并(text 追加),一条流在队列里最多占一个位置,
//     不会因为逐字推送挤掉权限请求等消息;
//   - 队列里只剩这一片时,距上一片不足 interval_ms 就再等一会儿(期间新片段继续并进来);
//     后面排着别的消息时立即发,保证顺序;
//   - 不计入发送 / 失败统计(草稿只是预览,送达只看定稿)。
inline constexpr const char* kStreamDeltaType = "stream_delta";

// 出站投递抽象。实现必须设置有限超时并最终返回;disable 会 join 投递 worker,
// 无法安全强杀停在任意第三方实现内部的线程。失败返回 false 并填 error。
class OutboundSender {
public:
    virtual ~OutboundSender() = default;
    virtual bool send(const OutboundMessage& msg, std::string* error) = 0;
};

struct RemoteControlStats {
    std::uint64_t outbound_sent = 0;
    std::uint64_t outbound_failed = 0;
    std::uint64_t outbound_dropped = 0;  // 队列满被丢弃(平台长时间不可达)
};

class RemoteControlHub {
public:
    RemoteControlHub() = default;
    ~RemoteControlHub();

    RemoteControlHub(const RemoteControlHub&) = delete;
    RemoteControlHub& operator=(const RemoteControlHub&) = delete;

    // 启用:记录会话、启动出站 worker。sender 允许为 null(此时消息留在队列里,
    // 不会投递)。重复 enable 会先 disable 再重建。
    void enable(std::string session_id, std::shared_ptr<OutboundSender> sender);
    void disable();
    bool enabled() const;

    // 消息进有界 FIFO,立即返回。session_id、timestamp_ms、seq 由 hub 填写。
    void notify_outbound(OutboundMessage message);

    // 把调用瞬间之前已排队的出站消息作为一个 drain-through barrier:若 worker
    // 和 sender 都可用,最多等待 5 秒,让该时刻的最后一条消息被 worker 从 FIFO
    // 接管。这样紧随其后的 disable() 会 join 正在 send 的 worker,而不是先清掉
    // 刚排队的最后几条回复。sender/worker 不可用时安全地立即返回;5 秒只约束
    // 额外的 barrier 等待,worker join 仍依赖 OutboundSender 的"有限超时并返回"契约。
    void drain_outbound();

    // 测试同步点:drain_outbound 已设好 barrier、即将开始等待时在持锁状态下调用。
    // 生产不注入;回调只能做通知,不得回头调用本 hub。
    void set_drain_wait_hook_for_test(std::function<void()> hook);

    RemoteControlStats stats() const;

    // 出站队列上限。平台不可达时丢最旧的而不是无界堆积。
    static constexpr std::size_t kMaxQueue = 256;

private:
    void worker_loop();
    void stop_worker_locked(std::unique_lock<std::mutex>& lk);

    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool enabled_ = false;
    bool stopping_ = false;
    std::string session_id_;
    std::shared_ptr<OutboundSender> sender_;
    std::deque<OutboundMessage> queue_;
    acecode::JoiningThread worker_;
    std::uint64_t next_seq_ = 1;
    std::uint64_t last_dequeued_seq_ = 0;
    // 非零时，入队端不得因 FIFO 满而淘汰该 seq 及之前的消息；否则
    // drain_outbound 的 barrier 可能永远等不到自己保护的消息。
    std::uint64_t drain_through_seq_ = 0;
    std::function<void()> drain_wait_hook_;
    RemoteControlStats stats_;
    std::chrono::steady_clock::time_point next_stream_at_{};  // 下一片流式草稿最早的发送时刻
};

} // namespace acecode::rc
