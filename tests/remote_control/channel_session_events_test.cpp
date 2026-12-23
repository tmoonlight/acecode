// 消息通道共用纯逻辑的单测:classify_session_event(会话事件 → IM 出站文本)与
// resume_session_target_exact(按会话目录条目的原始位置恢复会话)。
// 两者原在旧 remote control 的 session_channel_binder 里,随旧协议删除后单独成文件,
// 测试原样搬来。

#include <gtest/gtest.h>

#include "llm/inline_visual_blocks.hpp"
#include "permissions/permissions.hpp"
#include "remote_control/channel_session_events.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "tool/tool_executor.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

using acecode::SessionEventKind;
using acecode::rc::OutboundEventAction;
using acecode::rc::classify_session_event;

namespace {

namespace fs = std::filesystem;

#ifdef _WIN32
constexpr const char* kHomeEnv = "USERPROFILE";
#else
constexpr const char* kHomeEnv = "HOME";
#endif

// 会话落盘在 <home>/.acecode 下:测试期间把 home 指到临时目录,结束还原。
class ScopedHome {
public:
    explicit ScopedHome(const fs::path& home) {
        if (const char* cur = std::getenv(kHomeEnv)) {
            had_ = true;
            old_ = cur;
        }
        set(home.string());
    }
    ~ScopedHome() {
        if (had_) set(old_);
        else clear();
    }

private:
    static void set(const std::string& v) {
#ifdef _WIN32
        _putenv_s(kHomeEnv, v.c_str());
#else
        setenv(kHomeEnv, v.c_str(), 1);
#endif
    }
    static void clear() {
#ifdef _WIN32
        _putenv_s(kHomeEnv, "");
#else
        unsetenv(kHomeEnv);
#endif
    }
    bool had_ = false;
    std::string old_;
};

// 真 SessionRegistry + LocalSessionClient,不接模型(provider 为空)。
struct RegistryHarness {
    fs::path root;
    ScopedHome home;
    acecode::ToolExecutor tools;
    acecode::PermissionManager permissions;
    acecode::SessionRegistry registry;
    acecode::LocalSessionClient client;

    explicit RegistryHarness(const std::string& tag)
        : root(make_root(tag)), home(root / "home"), registry(make_deps(*this)),
          client(registry) {}

    ~RegistryHarness() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    static fs::path make_root(const std::string& tag) {
        auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        auto root = fs::temp_directory_path() /
                    ("acecode-channel-events-" + tag + "-" + std::to_string(now));
        fs::create_directories(root / "home");
        return root;
    }

    static acecode::SessionRegistryDeps make_deps(RegistryHarness& self) {
        acecode::SessionRegistryDeps d;
        d.provider_accessor = [] {
            return std::shared_ptr<acecode::LlmProvider>();
        };
        d.tools = &self.tools;
        d.cwd = (self.root / "ws").string();
        d.no_workspace_cache_root = (self.root / "cache" / "no-workspace").string();
        d.config = nullptr;
        d.template_permissions = &self.permissions;
        return d;
    }
};

} // namespace

// ---------- classify_session_event ----------

TEST(ClassifySessionEvent, AssistantMessageForwardsText) {
    const auto action = classify_session_event(
        SessionEventKind::Message,
        {{"role", "assistant"}, {"content", "hello from agent"}, {"is_tool", false}});
    EXPECT_EQ(action.kind, OutboundEventAction::Kind::AssistantText);
    EXPECT_EQ(action.text, "hello from agent");
}

// 场景:绑定了 Telegram 的会话回复「说明文字 + visual 代码块 + mermaid + 结论」。
// 期望:IM 收到说明文字、一句查看提示和结论,mermaid 原样保留,没有 HTML / SVG 源码
// —— visual 只有 Web / Desktop 画得出来,源码发进群聊只会刷屏。
TEST(ClassifySessionEvent, AssistantVisualBlocksBecomeViewHint) {
    const std::string intro = "说明文字\n\n";
    const std::string visual = "```visual\n<svg viewBox=\"0 0 10 10\"><rect/></svg>\n```";
    const std::string rest = "\n\n```mermaid\nflowchart TD\n  A --> B\n```\n\n结论";
    const auto action = classify_session_event(
        SessionEventKind::Message,
        {{"role", "assistant"}, {"content", intro + visual + rest}, {"is_tool", false}});
    EXPECT_EQ(action.kind, OutboundEventAction::Kind::AssistantText);
    EXPECT_EQ(action.text, intro + acecode::kInlineVisualPlaceholder + rest);
    EXPECT_EQ(action.text.find("<svg"), std::string::npos);
}

TEST(ClassifySessionEvent, IgnoresNonAssistantMessages) {
    const auto user = classify_session_event(
        SessionEventKind::Message,
        {{"role", "user"}, {"content", "hi"}, {"is_tool", false}});
    EXPECT_EQ(user.kind, OutboundEventAction::Kind::None);

    const auto system = classify_session_event(
        SessionEventKind::Message,
        {{"role", "system"}, {"content", "note"}, {"is_tool", false}});
    EXPECT_EQ(system.kind, OutboundEventAction::Kind::None);
}

TEST(ClassifySessionEvent, IgnoresToolAndBlankAssistantMessages) {
    const auto tool = classify_session_event(
        SessionEventKind::Message,
        {{"role", "assistant"}, {"content", "raw tool dump"}, {"is_tool", true}});
    EXPECT_EQ(tool.kind, OutboundEventAction::Kind::None);

    const auto blank = classify_session_event(
        SessionEventKind::Message,
        {{"role", "assistant"}, {"content", "  \n\t "}, {"is_tool", false}});
    EXPECT_EQ(blank.kind, OutboundEventAction::Kind::None);

    const auto missing = classify_session_event(
        SessionEventKind::Message, nlohmann::json{{"role", "assistant"}});
    EXPECT_EQ(missing.kind, OutboundEventAction::Kind::None);
}

// 需求④:普通工具调用一律抑制(不出站)。
TEST(ClassifySessionEvent, RegularToolStartSuppressed) {
    const auto action = classify_session_event(
        SessionEventKind::ToolStart,
        {{"tool", "bash"},
         {"args", {{"command", "git status"}}},
         {"command_preview", "git status"},
         {"is_task_complete", false}});
    EXPECT_EQ(action.kind, OutboundEventAction::Kind::None);

    // 缺 is_task_complete 字段的普通工具同样抑制。
    const auto no_flag = classify_session_event(
        SessionEventKind::ToolStart, nlohmann::json{{"tool", "bash"}});
    EXPECT_EQ(no_flag.kind, OutboundEventAction::Kind::None);

    const auto empty = classify_session_event(
        SessionEventKind::ToolStart, nlohmann::json::object());
    EXPECT_EQ(empty.kind, OutboundEventAction::Kind::None);
}

// 需求④:task_complete → 输出 args.summary 全文(作为 AssistantText)。
TEST(ClassifySessionEvent, TaskCompleteForwardsSummaryFullText) {
    const std::string summary = "已完成:改了 3 个文件并跑通全部测试。";
    // is_task_complete 布尔命中。
    const auto by_flag = classify_session_event(
        SessionEventKind::ToolStart,
        {{"tool", "task_complete"},
         {"is_task_complete", true},
         {"args", {{"summary", summary}}}});
    EXPECT_EQ(by_flag.kind, OutboundEventAction::Kind::AssistantText);
    EXPECT_EQ(by_flag.text, summary);

    // 仅靠 tool 名命中(无 is_task_complete 字段)也应识别。
    const auto by_name = classify_session_event(
        SessionEventKind::ToolStart,
        {{"tool", "task_complete"}, {"args", {{"summary", summary}}}});
    EXPECT_EQ(by_name.kind, OutboundEventAction::Kind::AssistantText);
    EXPECT_EQ(by_name.text, summary);

    // task_complete 但 summary 缺失/空白 → 不出站。
    const auto no_summary = classify_session_event(
        SessionEventKind::ToolStart,
        {{"tool", "task_complete"}, {"is_task_complete", true}, {"args", nlohmann::json::object()}});
    EXPECT_EQ(no_summary.kind, OutboundEventAction::Kind::None);
}

// 场景:task_complete 带「下一步」框的问题与回复按钮(字段名用 Claude 的 recap)。
// 期望:IM 没有按钮可点,问题与按钮文字接在总结后面一起发出,用户直接回复文字。
TEST(ClassifySessionEvent, TaskCompleteForwardsNextStepQuestion) {
    const auto action = classify_session_event(
        SessionEventKind::ToolStart,
        {{"tool", "task_complete"},
         {"is_task_complete", true},
         {"args", {{"recap", "修好了,还没提交。"},
                   {"ask", "现在提交吗?"},
                   {"actions", nlohmann::json::array({{{"label", "提交"}}, {{"label", "先不提交"}}})}}}});
    ASSERT_EQ(action.kind, OutboundEventAction::Kind::AssistantText);
    EXPECT_EQ(action.text, "修好了,还没提交。\n\n现在提交吗? (提交 / 先不提交)");
}

TEST(ClassifySessionEvent, ForwardsTranscriptErrorsWithoutProviderBodiesOrSecrets) {
    const std::string body = R"({"error":"private diagnostic"})";
    const auto auth = classify_session_event(SessionEventKind::Message,
        {{"role", "error"}, {"id", "error-1"}, {"content", "[Error] Login expired\n" + body},
         {"metadata", {{"transcript_only", true},
                       {"provider_error", {{"status_code", 401}, {"raw_body", body}}}}}});
    ASSERT_EQ(auth.kind, OutboundEventAction::Kind::ErrorText);
    EXPECT_NE(auth.text.find("HTTP 401"), std::string::npos);
    EXPECT_NE(auth.text.find("Login expired"), std::string::npos);
    EXPECT_EQ(auth.text.find("private diagnostic"), std::string::npos);

    const auto failure = classify_session_event(SessionEventKind::Message,
        {{"role", "error"}, {"content", "Failed with Bearer synthetic-token-value"}});
    EXPECT_EQ(failure.text, "Failed with Bearer [REDACTED]");

    // 在截断前脱敏,即使密钥横跨第 300 个码点也不能留下前缀。
    std::string prefix;
    for (int i = 0; i < 290; ++i) prefix += "错";
    const auto long_error = classify_session_event(SessionEventKind::Message,
        {{"role", "error"}, {"content", prefix + "sk-synthetic-key-123456789 trailing details"}});
    EXPECT_EQ(long_error.text, prefix + "[REDACTED]");
}

TEST(ClassifySessionEvent, KeepsRecoveryAdviceAndStatusInTheVisibleSummary) {
    const nlohmann::json metadata = {{"provider_error", {{"status_code", 400}, {"raw_body", "private body"}}}};
    const auto advice = acecode::rc::channel_error_text("[Error] HTTP 400: private body 请缩短输入。", metadata);
    EXPECT_EQ(advice, "[Error] HTTP 400 请缩短输入。");
    const auto long_text = acecode::rc::channel_error_text(std::string(320, 'x') + " HTTP 400", metadata);
    EXPECT_EQ(long_text.size(), 300u);
    EXPECT_EQ(long_text.find("HTTP 400"), 0u);
}

TEST(ClassifySessionEvent, IgnoresBlankMalformedAndToolErrors) {
    for (const auto& content : nlohmann::json::array({nullptr, 401, " \n\t"})) {
        const auto action = classify_session_event(SessionEventKind::Message,
            {{"role", "error"}, {"content", content}});
        EXPECT_EQ(action.kind, OutboundEventAction::Kind::None);
    }
    const auto tool = classify_session_event(SessionEventKind::Message,
        {{"role", "error"}, {"content", "tool output"}, {"is_tool", true}});
    EXPECT_EQ(tool.kind, OutboundEventAction::Kind::None);
}

// 独立错误事件的 reason 按字符(码点)截断到 300。
TEST(ClassifySessionEvent, ErrorForwardsReasonTruncatedTo300Codepoints) {
    const auto short_err = classify_session_event(
        SessionEventKind::Error, {{"reason", "模型返回 400:鉴权失效"}});
    EXPECT_EQ(short_err.kind, OutboundEventAction::Kind::ErrorText);
    EXPECT_EQ(short_err.text, "模型返回 400:鉴权失效");

    // 350 个中文字符 → 截到 300 字符(码点),不加省略号。
    std::string long_reason;
    for (int i = 0; i < 350; ++i) long_reason += "错";
    const auto truncated = classify_session_event(
        SessionEventKind::Error, {{"reason", long_reason}});
    ASSERT_EQ(truncated.kind, OutboundEventAction::Kind::ErrorText);
    // 每个"错"是 3 字节;300 码点 = 900 字节。
    EXPECT_EQ(truncated.text.size(), 900u);
    std::string expected300;
    for (int i = 0; i < 300; ++i) expected300 += "错";
    EXPECT_EQ(truncated.text, expected300);

    // 恰好 300 不截。
    const auto exact = classify_session_event(
        SessionEventKind::Error, {{"reason", expected300}});
    EXPECT_EQ(exact.text, expected300);

    // 空白 reason 不出站。
    const auto blank = classify_session_event(
        SessionEventKind::Error, {{"reason", "   "}});
    EXPECT_EQ(blank.kind, OutboundEventAction::Kind::None);
}

TEST(ClassifySessionEvent, OtherEventKindsAreIgnored) {
    // Token/Done/Reasoning 等事件不触发任何 channel 出站;Error 与 ToolStart
    // 有各自出站规则,不在此列。
    for (auto kind : {SessionEventKind::Token, SessionEventKind::Reasoning,
                      SessionEventKind::ToolUpdate, SessionEventKind::ToolEnd,
                      SessionEventKind::BusyChanged, SessionEventKind::Done,
                      SessionEventKind::Usage}) {
        const auto action = classify_session_event(
            kind, {{"role", "assistant"}, {"content", "x"}, {"tool", "bash"}});
        EXPECT_EQ(action.kind, OutboundEventAction::Kind::None);
    }
}

// ---------- resume_session_target_exact ----------

TEST(ResumeSessionTargetExact,
     ExactTargetResumeRestoresCrossWorkspaceAndNoWorkspaceIdentities) {
    RegistryHarness hx("session-target-resume");
    const auto find_info = [&hx](const std::string& id) {
        for (const auto& info : hx.client.list_sessions()) {
            if (info.id == id) return info;
        }
        return acecode::SessionInfo{};
    };

    const auto other_cwd = (hx.root / "other-workspace").string();
    fs::create_directories(other_cwd);
    acecode::SessionOptions cross_workspace;
    cross_workspace.cwd = other_cwd;
    const auto cross_id = hx.client.create_session(cross_workspace);
    const auto cross_info = find_info(cross_id);
    ASSERT_FALSE(cross_info.id.empty());
    auto* cross_entry = hx.registry.lookup(cross_id);
    ASSERT_NE(cross_entry, nullptr);
    ASSERT_EQ(cross_entry->sm->ensure_active_session_id(), cross_id);
    hx.registry.destroy(cross_id);
    acecode::rc::RcSessionTarget cross_target;
    cross_target.session_id = cross_id;
    cross_target.cwd = cross_info.cwd;
    cross_target.workspace_hash = cross_info.workspace_hash;
    ASSERT_TRUE(acecode::rc::resume_session_target_exact(hx.client, cross_target));
    const auto restored_cross = hx.registry.acquire(cross_id);
    ASSERT_NE(restored_cross, nullptr);
    EXPECT_FALSE(restored_cross->no_workspace);
    EXPECT_EQ(restored_cross->cwd, cross_info.cwd);
    EXPECT_EQ(restored_cross->workspace_hash, cross_info.workspace_hash);

    acecode::SessionOptions no_workspace;
    no_workspace.no_workspace = true;
    const auto no_workspace_id = hx.client.create_session(no_workspace);
    const auto no_workspace_info = find_info(no_workspace_id);
    ASSERT_FALSE(no_workspace_info.id.empty());
    auto* no_workspace_entry = hx.registry.lookup(no_workspace_id);
    ASSERT_NE(no_workspace_entry, nullptr);
    ASSERT_EQ(no_workspace_entry->sm->ensure_active_session_id(), no_workspace_id);
    hx.registry.destroy(no_workspace_id);
    acecode::rc::RcSessionTarget no_workspace_target;
    no_workspace_target.session_id = no_workspace_id;
    no_workspace_target.cwd = no_workspace_info.cwd;
    no_workspace_target.no_workspace = true;
    ASSERT_TRUE(acecode::rc::resume_session_target_exact(hx.client, no_workspace_target));
    const auto restored_no_workspace = hx.registry.acquire(no_workspace_id);
    ASSERT_NE(restored_no_workspace, nullptr);
    EXPECT_TRUE(restored_no_workspace->no_workspace);
    EXPECT_EQ(restored_no_workspace->cwd, no_workspace_info.cwd);
    EXPECT_TRUE(restored_no_workspace->workspace_hash.empty());

    hx.registry.destroy(cross_id);
    hx.registry.destroy(no_workspace_id);
}
