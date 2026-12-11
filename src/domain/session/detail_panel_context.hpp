#pragma once

#include "llm/llm_provider.hpp"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <vector>

// 会话右侧详情面板的页签快照:网页每发一条消息附带一份「发送那一刻面板里开着什么」,
// 服务端净化后记在这条用户消息的 metadata.detail_panel 里。
//
// 给模型的只有一行提示,而且只在「用户看得到的那个页签」和模型上次知道的不一样时才加
// (照 Codex 的做法:没变就不再发);完整的页签列表与每个页签的元数据由
// detail_panel_read 工具按需取。
//
// 页签标题、网址是网页或终端里的程序能随便改的,只进工具结果,不进那一行提示。
namespace acecode::detail_panel {

// 净化网页传来的快照;不是对象时返回空。结果的形状:
//   {"panel": "shown" | "hidden" | "window",   // 面板在主窗口里显示 / 收起 / 拉出成独立窗口
//    "active": <tabs 的下标,没有当前页签为 -1>,
//    "visible": <当前页签此刻用户看得到>,
//    "tabs": [{"kind": "file" | "terminal" | "browser" | "changes" | "side_chat" |
//              "tasks" | "simulator" | "new_tab", ...按类型的字段}]}
std::optional<nlohmann::json> sanitize_snapshot(const nlohmann::json& raw);

// 给模型那一行里描述「看得到的页签」的短语,只含类型和稳定标识(路径、页面 id),
// 不含任何网页 / 程序可控的文字。没有看得到的页签时返回 kNothingVisible。
// cwd 是会话工作目录:里面的文件写相对路径,省 token。
inline constexpr const char* kNothingVisible = "no tab visible";
std::string brief(const nlohmann::json& snapshot, const std::string& cwd);

// 根据当前 brief 与模型最近一次知道的 brief(announced,空 = 从没告诉过)决定要不要加
// 那一行;要加返回整行文字,不加返回空。force 用于编辑重发:被替换的那条可能正带着
// 上次的提示,所以只要有东西可说就再说一次。
std::string announcement_for(const std::string& current_brief,
                             const std::string& announced,
                             bool force);

// 页签的类型名(给模型和工具结果用):.pptx 文件是 "slide deck",其它照 kind。
std::string tab_label(const nlohmann::json& tab);

// 写在用户消息 metadata 里的键。
inline constexpr const char* kMetadataKey = "detail_panel";

// 一条用户消息带的面板信息:{"snapshot": ..., "brief": ..., "announced": bool}。
nlohmann::json message_metadata(const nlohmann::json& snapshot,
                                const std::string& brief,
                                bool announced);

// 每个会话的面板状态。SessionManager 在消息落盘、改写历史、恢复会话时更新它。
struct State {
    nlohmann::json snapshot;   // 最近一次收到的快照;null = 从没收到过
    std::string as_of;         // 带这份快照的消息的时间(ISO 8601)
    bool current = false;      // 最近一条用户亲发的消息带着快照(不是消息通道等别处发来的)
    std::string announced;     // 模型此刻历史里最近一次被告知的 brief;空 = 没有
};

class Tracker {
public:
    // 一条消息进了模型看得到的历史。
    void observe(const ChatMessage& message);
    // 历史整个换掉(恢复会话、回退、分叉):按新历史从头重算。
    void rescan(const std::vector<ChatMessage>& messages);
    // 上下文压缩后那一行提示可能已被摘要掉:下次有东西可说就再说一次。
    void forget_announcement() { state_.announced.clear(); }
    void reset() { state_ = State{}; }
    const State& state() const { return state_; }

private:
    State state_;
};

} // namespace acecode::detail_panel
