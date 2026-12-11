// 消息通道出站队列(RemoteControlHub)的单测:顺序与 seq、会话归属、队列上限、
// 投递失败计数、disable 之前的排空屏障。旧 remote control 的入站路由已删除。
#include <gtest/gtest.h>

#include "remote_control/remote_control_hub.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using acecode::rc::OutboundMessage;
using acecode::rc::OutboundSender;
using acecode::rc::RemoteControlHub;

namespace {

// 记录所有投递的假 sender,支持带超时等待第 N 条到达(出站走 hub 内部
// worker 线程,断言前必须等待而不是 sleep 碰运气)。
class FakeSender : public OutboundSender {
public:
    bool send(const OutboundMessage& msg, std::string* /*error*/) override {
        std::lock_guard<std::mutex> lk(mu_);
        sent_.push_back(msg);
        cv_.notify_all();
        return succeed;
    }

    bool wait_for_count(std::size_t n, std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lk(mu_);
        return cv_.wait_for(lk, timeout, [&] { return sent_.size() >= n; });
    }

    std::vector<OutboundMessage> sent() {
        std::lock_guard<std::mutex> lk(mu_);
        return sent_;
    }

    bool succeed = true;

private:
    std::mutex mu_;
    std::condition_variable cv_;
    std::vector<OutboundMessage> sent_;
};

// 可控阻塞的 sender:send 进入后停在闸门上直到 release,用于确定性地制造
// "worker 正在投递中、队列持续堆积"的状态。
class GateSender : public OutboundSender {
public:
    bool send(const OutboundMessage& msg, std::string* /*error*/) override {
        std::unique_lock<std::mutex> lk(mu_);
        sent_.push_back(msg);
        entered_ = true;
        cv_.notify_all();
        cv_.wait(lk, [&] { return released_; });
        return true;
    }

    bool wait_until_entered(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lk(mu_);
        return cv_.wait_for(lk, timeout, [&] { return entered_; });
    }

    void release() {
        std::lock_guard<std::mutex> lk(mu_);
        released_ = true;
        cv_.notify_all();
    }

    std::vector<OutboundMessage> sent() {
        std::lock_guard<std::mutex> lk(mu_);
        return sent_;
    }

private:
    std::mutex mu_;
    std::condition_variable cv_;
    bool entered_ = false;
    bool released_ = false;
    std::vector<OutboundMessage> sent_;
};

class EventLatch {
public:
    void signal() {
        std::lock_guard<std::mutex> lk(mu_);
        signaled_ = true;
        cv_.notify_all();
    }

    bool wait(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lk(mu_);
        return cv_.wait_for(lk, timeout, [&] { return signaled_; });
    }

private:
    std::mutex mu_;
    std::condition_variable cv_;
    bool signaled_ = false;
};

OutboundMessage text_message(const std::string& text) {
    OutboundMessage message;
    message.type = "assistant_message";
    message.text = text;
    return message;
}

} // namespace

// 场景:投影把带引用与附件的文件消息交给 hub,调用方误填了别的 session_id。
// 期望:引用上下文与附件原样送达;session_id 一律改成 enable 时绑定的会话,seq 已分配。
TEST(RemoteControlHub, StructuredChannelMessageKeepsQuotesFilesAndBoundIdentity) {
    auto sender = std::make_shared<FakeSender>();
    RemoteControlHub hub;
    hub.enable("bound-session", sender);
    OutboundMessage message;
    message.type = "file";
    message.session_id = "wrong-session";
    message.in_reply_to = "incoming-id";
    message.attachment = {{"id", "attachment-id"}};
    hub.notify_outbound(message);
    ASSERT_TRUE(sender->wait_for_count(1, std::chrono::seconds(2)));
    const auto sent = sender->sent().front();
    EXPECT_EQ(sent.session_id, "bound-session");
    EXPECT_EQ(sent.in_reply_to, "incoming-id");
    EXPECT_GT(sent.seq, 0u);
    EXPECT_EQ(sent.attachment["id"], "attachment-id");
    hub.disable();
}

// 场景:连续两条出站。期望:按入队顺序投递,seq 递增,统计计入 sent。
TEST(RemoteControlHub, OutboundDeliversInOrderWithSeq) {
    RemoteControlHub hub;
    auto sender = std::make_shared<FakeSender>();
    hub.enable("sess-9", sender);

    hub.notify_outbound(text_message("first"));
    hub.notify_outbound(text_message("second"));
    ASSERT_TRUE(sender->wait_for_count(2, std::chrono::seconds(5)));

    auto sent = sender->sent();
    ASSERT_EQ(sent.size(), 2u);
    EXPECT_EQ(sent[0].text, "first");
    EXPECT_EQ(sent[1].text, "second");
    EXPECT_LT(sent[0].seq, sent[1].seq);
    EXPECT_EQ(sent[0].session_id, "sess-9");
    EXPECT_GT(sent[0].timestamp_ms, 0);

    // stats 断言必须放在 disable(join worker)之后:sender 收到消息的时刻
    // worker 还没从 send() 返回,stats 更新发生在其后,先断言会偶发读到旧值。
    hub.disable();
    EXPECT_EQ(hub.stats().outbound_sent, 2u);
}

// 场景:没有 sender、或已 disable 时仍有出站。期望:静默忽略,不入队也不崩溃;
// 重新 enable 后从新消息开始正常投递。
TEST(RemoteControlHub, OutboundWithoutSenderOrAfterDisableIsNoop) {
    RemoteControlHub hub;
    hub.enable("sess-1", nullptr);
    hub.notify_outbound(text_message("ignored-no-sender"));
    hub.disable();
    hub.notify_outbound(text_message("ignored-disabled"));
    EXPECT_FALSE(hub.enabled());

    auto sender = std::make_shared<FakeSender>();
    hub.enable("sess-1", sender);
    EXPECT_TRUE(hub.enabled());
    hub.notify_outbound(text_message("real"));
    ASSERT_TRUE(sender->wait_for_count(1, std::chrono::seconds(5)));
    hub.disable();
    ASSERT_EQ(sender->sent().size(), 1u);
    EXPECT_EQ(sender->sent()[0].text, "real");
}

// 场景:平台长时间不可达(sender 阻塞),出站持续堆积超过 kMaxQueue。
// 期望:丢最旧的并计入 outbound_dropped,而不是无界占用内存。
TEST(RemoteControlHub, OutboundQueueOverflowDropsOldest) {
    RemoteControlHub hub;
    auto gate = std::make_shared<GateSender>();
    hub.enable("sess-1", gate);

    // 先送一条并等 worker 真正进入 send 阻塞:此后队列状态完全由本线程控制,
    // 溢出计数才是确定值。
    hub.notify_outbound(text_message("in-flight"));
    ASSERT_TRUE(gate->wait_until_entered(std::chrono::seconds(5)));

    const std::size_t overflow = 5;
    for (std::size_t i = 0; i < RemoteControlHub::kMaxQueue + overflow; ++i) {
        hub.notify_outbound(text_message("msg-" + std::to_string(i)));
    }
    EXPECT_EQ(hub.stats().outbound_dropped, overflow);

    gate->release();
    hub.disable();
}

// 场景:投递失败(平台返回错误)。期望:计入 outbound_failed,worker 继续
// 处理后续消息而不是停摆。
TEST(RemoteControlHub, OutboundFailureCountedAndWorkerContinues) {
    RemoteControlHub hub;
    auto sender = std::make_shared<FakeSender>();
    sender->succeed = false;
    hub.enable("sess-1", sender);

    hub.notify_outbound(text_message("a"));
    hub.notify_outbound(text_message("b"));
    ASSERT_TRUE(sender->wait_for_count(2, std::chrono::seconds(5)));
    hub.disable();
    EXPECT_EQ(hub.stats().outbound_failed, 2u);
    EXPECT_EQ(hub.stats().outbound_sent, 0u);
}

// 场景:通道关闭时 worker 正卡在投递上,队列里还有本回合最后一条回复。
// 期望:drain_outbound 等到这条回复被 worker 接管后才返回,随后 disable 不会把它
// 从队列里清掉。回归:没有排空屏障时 disable 的 queue_.clear() 会丢掉最后的回复。
TEST(RemoteControlHub, DrainDeliversQueuedTailBeforeDisable) {
    RemoteControlHub hub;
    auto sender = std::make_shared<GateSender>();
    hub.enable("sess-1", sender);
    hub.notify_outbound(text_message("block-worker"));
    ASSERT_TRUE(sender->wait_until_entered(std::chrono::seconds(5)));
    hub.notify_outbound(text_message("last-reply"));

    EventLatch waiting;
    hub.set_drain_wait_hook_for_test([&waiting] { waiting.signal(); });
    std::atomic<bool> drain_returned{false};
    std::thread off([&] {
        hub.drain_outbound();
        drain_returned = true;
        hub.disable();
    });
    ASSERT_TRUE(waiting.wait(std::chrono::seconds(5)));
    EXPECT_FALSE(drain_returned.load());

    sender->release();
    off.join();
    hub.set_drain_wait_hook_for_test({});

    const auto sent = sender->sent();
    ASSERT_EQ(sent.size(), 2u);
    EXPECT_EQ(sent[0].text, "block-worker");
    EXPECT_EQ(sent[1].text, "last-reply");
}

// 场景:排空屏障等待期间,又有大量出站把 FIFO 填满。
// 期望:满队列时拒绝屏障之后的新消息,不能淘汰屏障前已排队的回复。
TEST(RemoteControlHub, DrainBarrierProtectsQueuedTailFromOverflow) {
    RemoteControlHub hub;
    auto sender = std::make_shared<GateSender>();
    hub.enable("sess-1", sender);
    hub.notify_outbound(text_message("block-worker"));
    ASSERT_TRUE(sender->wait_until_entered(std::chrono::seconds(5)));
    hub.notify_outbound(text_message("last-reply"));

    EventLatch waiting;
    hub.set_drain_wait_hook_for_test([&waiting] { waiting.signal(); });
    std::thread drain([&] { hub.drain_outbound(); });
    ASSERT_TRUE(waiting.wait(std::chrono::seconds(5)));

    for (std::size_t i = 0; i < RemoteControlHub::kMaxQueue; ++i) {
        hub.notify_outbound(text_message("post-drain-overflow"));
    }
    sender->release();
    drain.join();
    hub.set_drain_wait_hook_for_test({});
    hub.disable();

    const auto sent = sender->sent();
    ASSERT_GE(sent.size(), 2u);
    EXPECT_EQ(sent[0].text, "block-worker");
    EXPECT_EQ(sent[1].text, "last-reply");
}

// 场景:sender 为空或 worker 未运行时排空。期望:立即返回,不能等待不存在的投递者。
TEST(RemoteControlHub, DrainWithoutSenderOrWorkerReturnsImmediately) {
    RemoteControlHub idle;
    idle.drain_outbound();

    RemoteControlHub hub;
    hub.enable("sess-1", nullptr);
    hub.notify_outbound(text_message("ignored"));
    hub.drain_outbound();
    hub.disable();
    hub.drain_outbound();
}

// 场景:重复 enable 换绑会话。期望:旧 worker 干净退出,新消息以新会话名义投递。
TEST(RemoteControlHub, ReenableRebindsSessionAndRestartsWorker) {
    RemoteControlHub hub;
    auto first = std::make_shared<FakeSender>();
    hub.enable("sess-a", first);
    hub.notify_outbound(text_message("one"));
    ASSERT_TRUE(first->wait_for_count(1, std::chrono::seconds(5)));

    auto second = std::make_shared<FakeSender>();
    hub.enable("sess-b", second);
    hub.notify_outbound(text_message("two"));
    ASSERT_TRUE(second->wait_for_count(1, std::chrono::seconds(5)));
    hub.disable();

    EXPECT_EQ(first->sent().size(), 1u);
    ASSERT_EQ(second->sent().size(), 1u);
    EXPECT_EQ(second->sent()[0].session_id, "sess-b");
    EXPECT_GT(second->sent()[0].seq, first->sent()[0].seq);
}

namespace {

OutboundMessage delta_message(const std::string& stream_id, const std::string& text, int interval_ms) {
    OutboundMessage message;
    message.type = acecode::rc::kStreamDeltaType;
    message.text = text;
    message.payload = {{"stream_id", stream_id}, {"interval_ms", interval_ms}};
    return message;
}

} // namespace

// 场景:平台正在发一条慢消息(闸门卡住 worker),其间同一条流来了 300 片草稿,随后是一条普通消息。
// 期望:300 片在队列里合并成一片(文字按顺序拼接),普通消息排在它后面;没有任何消息因队列满被丢弃。
// 回归保护:逐字入队会让 256 条上限的队列挤掉权限请求等重要消息。
TEST(RemoteControlHub, StreamDeltasMergeWhileQueued) {
    RemoteControlHub hub;
    auto gate = std::make_shared<GateSender>();
    hub.enable("sess", gate);
    hub.notify_outbound(text_message("slow"));
    ASSERT_TRUE(gate->wait_until_entered(std::chrono::seconds(5)));
    for (int i = 0; i < 300; ++i) hub.notify_outbound(delta_message("s1", "a", 0));
    hub.notify_outbound(text_message("after"));
    gate->release();
    hub.drain_outbound();
    hub.disable();
    const auto sent = gate->sent();
    ASSERT_EQ(sent.size(), 3u);
    EXPECT_EQ(sent[1].type, acecode::rc::kStreamDeltaType);
    EXPECT_EQ(sent[1].text, std::string(300, 'a'));
    EXPECT_EQ(sent[2].text, "after");
    EXPECT_EQ(hub.stats().outbound_dropped, 0u);
}

// 场景:流式草稿按 200 毫秒的间隔发;第一片发出后紧接着又来一片,队列里只有它。
// 期望:第二片至少等到间隔满才发;草稿不计入发送统计(送达只看定稿)。
TEST(RemoteControlHub, StreamDeltasArePacedByTheirInterval) {
    RemoteControlHub hub;
    auto sender = std::make_shared<FakeSender>();
    hub.enable("sess", sender);
    hub.notify_outbound(delta_message("s1", "a", 200));
    ASSERT_TRUE(sender->wait_for_count(1, std::chrono::seconds(5)));
    const auto first_sent = std::chrono::steady_clock::now();
    hub.notify_outbound(delta_message("s1", "b", 200));
    ASSERT_TRUE(sender->wait_for_count(2, std::chrono::seconds(5)));
    EXPECT_GE(std::chrono::steady_clock::now() - first_sent, std::chrono::milliseconds(150));
    hub.disable();
    EXPECT_EQ(hub.stats().outbound_sent, 0u);
}
