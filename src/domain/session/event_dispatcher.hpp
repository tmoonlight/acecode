#pragma once

// EventDispatcher: AgentLoop 的事件广播 + seq 编号 + 环形回放缓存。
// 每个 AgentLoop 实例持有一个 EventDispatcher,负责:
//   - 给每个 emit 分配单调递增 seq(从 1 开始)
//   - 缓存最近 N 个事件(默认 1024),同时限制计量内存为 8 MiB。
//     超大单条事件仍实时投递,但不进入回放缓存。
//   - 维护 listener 列表(unordered_map<SubscriptionId, listener>),emit 时
//     遍历调用
//   - subscribe(since_seq) 时把缓存里 seq > since_seq 的事件按序回放给该
//     listener,再切换到实时投递(有序保证见下)
//
// 线程模型:
//   - emit() 由 AgentLoop worker 线程调用
//   - subscribe/unsubscribe 由 HTTP handler 线程调用(可能多个并发)
//   - listener 内部的回调可能跨网络发送,emit/subscribe 都不持锁调 listener
//   - 同一个订阅最多一个 drainer;并发 emit 只入该订阅的 pending,由 drainer
//     在锁外严格按 seq 调 listener,所以 listener 不会被并发/逆序调用
//
// 有序投递保证(修复 replay 与 live 抢道乱序丢帧):
//   listener 注册后立即进入 catch-up 态。这段时间 emit() 不直接调它,而是把
//   实时事件按 seq 顺序压入该订阅的 pending 队列。subscribe 线程先把历史事件
//   按序回放,再 flush pending,最后在同一把锁内翻转出 catch-up 态切到有序 drain。
//   于是 listener 永远先收全历史、再收实时,且全程严格 seq 递增 —— 不会出现
//   "实时新帧抢在历史旧帧之前送达、被客户端按 seq 误判为过期而丢弃" 的问题。

#include "session_client.hpp"
#include "session_activity_state.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace acecode {

class EventDispatcher {
public:
    using EventListener  = SessionClient::EventListener;
    using EventObserver  = SessionClient::EventListener;
    using SubscriptionId = SessionClient::SubscriptionId;

    struct EmitOptions {
        // Buffered events are replayed to reconnecting clients via
        // subscribe(since_seq). Transient progress ticks can set this false so
        // they are delivered live without evicting durable transcript events.
        bool buffered = true;

        // When non-empty and buffered=true, only the latest buffered event for
        // the same coalesce_key is retained. Listeners still receive every live
        // event; replay clients receive the latest state only.
        std::string coalesce_key;
    };

    static constexpr std::size_t default_buffer_byte_capacity = 8 * 1024 * 1024;

    explicit EventDispatcher(
        std::size_t buffer_capacity = 1024,
        std::size_t buffer_byte_capacity = default_buffer_byte_capacity);

    // 由 AgentLoop 调用。线程安全。返回分配的 seq(从 1 开始)。
    std::uint64_t emit(SessionEventKind kind, nlohmann::json payload);
    std::uint64_t emit(SessionEventKind kind, nlohmann::json payload, EmitOptions options);

    // Installs one internal observer using the same ordered, lock-free callback
    // delivery machinery as normal subscriptions. The observer sees future
    // events only and is excluded from listener_count(). Passing an empty
    // callback clears it.
    void set_observer(EventObserver observer);

    // 注册一个 listener。`since_seq` > 0 时先按 seq 顺序回放缓存里
    // seq > since_seq 的事件给这个 listener,再切到实时投递;回放期间产生的
    // 实时事件会被排队并在回放后按序补发(见文件头 "有序投递保证")。返回 id
    // 供 unsubscribe 用。线程安全。
    SubscriptionId subscribe(EventListener listener, std::uint64_t since_seq = 0,
                             bool replay_from_start = false);

    // 退订。线程安全;退订一个不存在的 id 是 no-op。
    void unsubscribe(SubscriptionId id);
    // Wait for admitted callbacks, except when called from this subscription's
    // own delivery stack. Caller must not hold locks needed by the listener.
    void unsubscribe_and_wait(SubscriptionId id);

    // 当前最大 seq(用于客户端记录"我看到哪了")。
    std::uint64_t current_seq() const { return seq_counter_.load(); }

    // 本分发器实例的编号,构造时随机生成、之后不变。seq 只在同一实例内单调:
    // daemon 重启或会话运行实体重建后 seq 会从 1 重新数,客户端靠这个编号发现
    // 「手里的 seq 属于旧实例」,否则新事件会被当成过期帧全部丢弃。
    const std::string& instance_id() const { return instance_id_; }

    // 测试用: 当前活跃 listener 数。
    std::size_t listener_count() const;

    // Coherent presentation snapshot even when transient events are not replayed.
    nlohmann::json activity_snapshot() const;

    // Return the cursor and the buffered, uncommitted visible text at that
    // cursor under one lock. Only text tokens belong to the live reply.
    std::pair<std::uint64_t, std::string> live_reply_snapshot() const;

private:
    struct BufferedEvent {
        SessionEvent event;
        std::size_t bytes = 0;
        std::string coalesce_key;
    };

    // 单个订阅的投递状态。catching_up=true 表示 subscribe 还在按序回放历史事件,
    // 此时 emit() 把实时事件压入 pending;回放结束后由 subscribe 线程 flush。
    // delivering=true 表示已有 emit 线程负责在锁外 drain,其它 emit 只排队。
    struct Subscription {
        EventListener             listener;
        bool                      catching_up = false;
        bool                      delivering = false;
        std::deque<SessionEvent>  pending;
        std::size_t               in_flight = 0; // Protected by dispatcher mu_.
        std::condition_variable   drained;
    };

    void drain_subscription(SubscriptionId id,
                            const std::shared_ptr<Subscription>& sub);
    bool deliver_to_subscription(SubscriptionId id,
                                 const std::shared_ptr<Subscription>& sub,
                                 const SessionEvent& event);
    void unsubscribe_impl(SubscriptionId id, bool wait);
    void deliver_to_listener(SubscriptionId id, const EventListener& listener,
                             const SessionEvent& evt) const;
    void push_to_buffer(const SessionEvent& evt, const std::string& coalesce_key = {});
    void erase_buffered_event(std::deque<BufferedEvent>::iterator it);

    const std::string          instance_id_;
    std::atomic<std::uint64_t> seq_counter_{0};
    std::atomic<SubscriptionId> next_sub_id_{1};
    SessionActivityState activity_; // Guarded by mu_, no callbacks or IO.
    std::size_t                buffer_capacity_;
    std::size_t                buffer_byte_capacity_;
    std::size_t                buffered_bytes_ = 0;

    mutable std::mutex                                                mu_;
    std::deque<BufferedEvent>                                         buffer_;
    std::unordered_map<std::string, std::uint64_t>                    coalesced_seq_by_key_;
    std::unordered_map<SubscriptionId, std::shared_ptr<Subscription>> subscriptions_;
    // Only removed subscriptions with an admitted callback remain here.
    std::unordered_map<SubscriptionId, std::weak_ptr<Subscription>> retired_;
    SubscriptionId observer_subscription_id_ = 0;
};

} // namespace acecode
