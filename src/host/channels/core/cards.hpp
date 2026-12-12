#pragma once

// 富消息(docs/channel-platform-plugin.md「Rich messages」)的纯逻辑部分:
//   - 卡片 JSON 的拼装。每张卡片都带固定标识 acecode:"card/1"、类型、随机 id 与兜底文字
//     (没有卡片能力的平台照旧收到的那段文字,逐字不变);
//   - 卡片簿:一个聊天里发出过、还有效的卡片,按钮按下时据此判断是否已失效;
//   - 流式草稿里可以先发出去的那部分正文。
// 不持锁、不发送;调用方(Projection、Conversations)负责线程安全与投递。

#include "channels/core/paging.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace acecode::channels::core {

inline constexpr const char* kCardMarker = "card/1";
inline constexpr const char* kStaleCardNotice = "这张卡片已失效,请在最新的消息里操作。";

// 卡片 id:c_ 加 12 个随机 URL 安全字符。不可预测:模型回复里抄来的卡片按不动真按钮。
std::string new_card_id();
// 流式回复的 id:s_ 加随机字符。
std::string new_stream_id();

// 按钮:按下即把 command 作为用户消息发回(带 card_action)。
nlohmann::json command_action(const std::string& id, const std::string& label, const std::string& command,
                              const std::string& style = {});
// 按钮:把 fill 放进输入框,等用户补全后再发(需要参数的命令)。
nlohmann::json fill_action(const std::string& id, const std::string& label, const std::string& fill);

// 基本卡片:acecode / type / id / fallback_text。
nlohmann::json make_card(const std::string& type, const std::string& fallback_text);

nlohmann::json notice_card(const std::string& text, bool error = false);
nlohmann::json permission_card(const std::string& request_id, const std::string& tool, const std::string& args,
                               const std::string& fallback_text);
// prompt 是 ChannelQuestionAction::prompt;now_ms 用来把剩余秒数换成到期时刻。
nlohmann::json question_card(const nlohmann::json& prompt, const std::string& fallback_text, std::int64_t now_ms);
// task_complete 的参数(JSON 文本);没有可点的按钮时返回 null(照旧发文字)。
nlohmann::json next_step_card(const std::string& arguments_json, const std::string& fallback_text);
// 带编号条目的列表卡片(会话、可引用的会话、技能)。
struct CardListItem {
    std::string title;
    std::string subtitle;
    bool current = false;
    nlohmann::json actions = nlohmann::json::array();
};
struct CardList {
    std::string title;                // 为空时不是列表(普通长文本分页)
    std::vector<CardListItem> items;  // 与分页的行一一对应
};
// 分页输出的第 page 页:有列表时是 list 卡片,否则是 notice 卡片(多页时带翻页按钮)。
nlohmann::json paged_card(const PagedOutput& output, std::size_t page, const CardList& list);
struct ChoiceOption {
    std::string label;
    std::string description;
    bool current = false;
    std::string command;
};
nlohmann::json choice_card(const std::string& title, const std::vector<ChoiceOption>& options,
                           const std::string& body, const std::string& fallback_text);
nlohmann::json status_card(const std::string& title, const std::vector<std::pair<std::string, std::string>>& fields,
                           const std::string& body, const std::string& fallback_text);

// 图片消息(image 卡片):data 是 base64。kind 为 visual / mermaid(回复里的图画成的图片)、
// viewed(工具结果里 AI 看过的图:截图、读图、MCP 返回的图)、generated(image_generate 生成的图)
// 或 attachment(回复里附带的图片);index 对应正文里的「[图 N]」(其它为 0)。
// 工具结果里的图另带 title(「已查看图像」/「已生成图像」)、tool(原生工具名)与 tool_call_id。
struct ImageCardFields {
    std::string kind;
    std::string data_base64;
    std::string mime_type;
    int width = 0;
    int height = 0;
    std::size_t bytes = 0;
    int index = 0;
    std::string stream_id;
    std::string name;
    std::string title;
    std::string tool;
    std::string tool_call_id;
};
nlohmann::json image_card(const ImageCardFields& fields, const std::string& fallback_text);
// 正文里图的位置标记:「[图 1]」。
std::string figure_marker(int index);

// 一张卡片之后的状态变化(update_card 的参数,不含 address)。
nlohmann::json card_update(const nlohmann::json& card, const std::string& state, const std::string& text);

// 流式草稿里可以先发出去的部分:顶层 visual 代码块换成占位行,还没闭合的 visual 块
// 以及可能是代码块围栏开头的末行先不发(否则后面会变成占位,已发出的前缀对不上),
// 末尾残缺的 UTF-8 字节也不发。
// figures_as_images:插件收图片消息时,visual 与 mermaid 块都换成「[图 N]」(与定稿一致),没闭合的先不发。
std::string stream_visible_text(const std::string& raw, bool figures_as_images = false);
std::size_t utf8_codepoints(const std::string& text);

// 一个聊天里发出过的卡片。tag 用来成批关闭(同一个提问、同一类列表);有容量上限,
// 太旧的卡片被挤出去以后按失效处理。
class CardBook {
public:
    struct Entry {
        std::string id;
        std::string type;
        std::string tag;
        bool open = true;
        nlohmann::json card;  // 只存 update_card 需要的 id 与 type
    };

    explicit CardBook(std::size_t capacity = 200) : capacity_(capacity) {}

    void add(const nlohmann::json& card, const std::string& tag);
    std::optional<Entry> find(const std::string& id) const;
    // 关闭并返回之前还开着的卡片。
    std::vector<Entry> close_tag(const std::string& tag);
    std::vector<Entry> close_tag_prefix(const std::string& prefix);
    std::optional<Entry> close(const std::string& id);
    void clear() { entries_.clear(); }

private:
    std::size_t capacity_;
    std::deque<Entry> entries_;
};

} // namespace acecode::channels::core
