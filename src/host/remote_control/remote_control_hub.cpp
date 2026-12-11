#include "utils/joining_thread.hpp"
#include "remote_control_hub.hpp"

#include "utils/logger.hpp"

#include <algorithm>
#include <chrono>

namespace acecode::rc {

namespace {

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

constexpr auto kDrainTimeout = std::chrono::seconds(5);

bool is_stream_delta(const OutboundMessage& msg) { return msg.type == kStreamDeltaType; }

std::string stream_id_of(const OutboundMessage& msg) {
    return msg.payload.is_object() ? msg.payload.value("stream_id", std::string{}) : std::string{};
}

} // namespace

RemoteControlHub::~RemoteControlHub() {
    // 析构不能抛异常。
    try {
        disable();
    } catch (...) {
    }
}

void RemoteControlHub::drain_outbound() {
    std::unique_lock<std::mutex> lk(mu_);

    // sender 未安装时 worker 不能 dequeue；worker 未运行时也没有进展者。
    // 这两种情况下不能把排空变成无限等待。已在队列中的消息仍遵循原有
    // enable/disable 生命周期。
    if (!worker_.joinable() || !sender_) return;

    // 只等待调用瞬间真实留在 FIFO 中的尾消息。next_seq_ 也会为因
    // drain barrier 满队列而拒绝的新消息递增；以它为目标会等待一个
    // 从未入队、因而永远不会 dequeue 的 seq。
    if (queue_.empty()) return;
    const std::uint64_t barrier_seq = queue_.back().seq;
    if (barrier_seq <= last_dequeued_seq_) return;
    drain_through_seq_ = std::max(drain_through_seq_, barrier_seq);
    if (drain_wait_hook_) drain_wait_hook_();
    cv_.notify_all();
    cv_.wait_for(lk, kDrainTimeout, [this, barrier_seq] {
        return last_dequeued_seq_ >= barrier_seq || !sender_ || stopping_ ||
               !worker_.joinable();
    });
    if (last_dequeued_seq_ < barrier_seq) {
        // 额外的 5 秒上限约束 barrier 自身增加的等待。worker join 仍依赖
        // OutboundSender 的有限返回契约。超时后关闭优先，尚未被 worker 接管的
        // 尾部消息按既有 disable 语义清理。
        if (drain_through_seq_ <= barrier_seq) drain_through_seq_ = 0;
        LOG_WARN("[channels] timed out draining outbound queue through seq=" +
                 std::to_string(barrier_seq));
    }
}

void RemoteControlHub::set_drain_wait_hook_for_test(std::function<void()> hook) {
    std::lock_guard<std::mutex> lk(mu_);
    drain_wait_hook_ = std::move(hook);
}

void RemoteControlHub::enable(std::string session_id,
                              std::shared_ptr<OutboundSender> sender) {
    disable();
    std::unique_lock<std::mutex> lk(mu_);
    enabled_ = true;
    stopping_ = false;
    session_id_ = std::move(session_id);
    sender_ = std::move(sender);
    queue_.clear();
    // seq 跨 enable 生命周期保持单调；被本次重建清掉的旧消息应被视作
    // 已越过，避免一次没有新出站的 drain barrier 等待不存在的 seq。
    last_dequeued_seq_ = next_seq_ - 1;
    drain_through_seq_ = 0;
    worker_ = acecode::JoiningThread([this] { worker_loop(); });
}

void RemoteControlHub::disable() {
    std::unique_lock<std::mutex> lk(mu_);
    enabled_ = false;
    stop_worker_locked(lk);
    sender_.reset();
    queue_.clear();
    drain_through_seq_ = 0;
}

void RemoteControlHub::stop_worker_locked(std::unique_lock<std::mutex>& lk) {
    if (!worker_.joinable()) return;
    stopping_ = true;
    cv_.notify_all();
    // join 必须放锁外,worker 退出前还要拿一次锁。
    acecode::JoiningThread to_join = std::move(worker_);
    lk.unlock();
    to_join.join();
    lk.lock();
    stopping_ = false;
}

bool RemoteControlHub::enabled() const {
    std::lock_guard<std::mutex> lk(mu_);
    return enabled_;
}

void RemoteControlHub::notify_outbound(OutboundMessage msg) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!enabled_ || !sender_) return;
    if (is_stream_delta(msg) && !queue_.empty()) {
        // 同一条流还没发出的片段在队尾:并进去,不另占位置。
        auto& back = queue_.back();
        if (is_stream_delta(back) && stream_id_of(back) == stream_id_of(msg)) {
            back.text += msg.text;
            cv_.notify_all();
            return;
        }
    }
    msg.session_id = session_id_;
    msg.timestamp_ms = now_ms();
    msg.seq = next_seq_++;
    if (queue_.size() >= kMaxQueue) {
        if (drain_through_seq_ != 0 && queue_.front().seq <= drain_through_seq_) {
            ++stats_.outbound_dropped;
            return;
        }
        queue_.pop_front();
        ++stats_.outbound_dropped;
    }
    queue_.push_back(std::move(msg));
    cv_.notify_all();
}

RemoteControlStats RemoteControlHub::stats() const {
    std::lock_guard<std::mutex> lk(mu_);
    return stats_;
}

void RemoteControlHub::worker_loop() {
    std::unique_lock<std::mutex> lk(mu_);
    while (true) {
        cv_.wait(lk, [this] {
            return stopping_ || (!queue_.empty() && sender_ != nullptr);
        });
        if (stopping_) return;
        if (is_stream_delta(queue_.front()) && queue_.size() == 1 &&
            std::chrono::steady_clock::now() < next_stream_at_) {
            // 草稿节流:等到间隔满,或者后面来了别的消息(那就立即发,保证顺序)。
            const auto until = next_stream_at_;
            cv_.wait_until(lk, until, [this] { return stopping_ || queue_.size() != 1 || sender_ == nullptr; });
            continue;
        }
        OutboundMessage msg = std::move(queue_.front());
        queue_.pop_front();
        last_dequeued_seq_ = msg.seq;
        if (drain_through_seq_ != 0 &&
            last_dequeued_seq_ >= drain_through_seq_) {
            drain_through_seq_ = 0;
        }
        cv_.notify_all();
        std::shared_ptr<OutboundSender> sender = sender_;
        lk.unlock();

        std::string error;
        const bool ok = sender->send(msg, &error);

        lk.lock();
        if (is_stream_delta(msg)) {
            const auto interval = msg.payload.is_object() ? msg.payload.value("interval_ms", 0) : 0;
            next_stream_at_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(interval);
            continue;
        }
        if (ok) {
            ++stats_.outbound_sent;
        } else {
            ++stats_.outbound_failed;
            LOG_WARN("[channels] outbound send failed (seq=" +
                     std::to_string(msg.seq) + "): " + error);
        }
    }
}

} // namespace acecode::rc
