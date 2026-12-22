#pragma once

// 会话里用户提问的目录:每条提问在记录里的位置,加上悬停预览用的问题 / 回答摘要。
// 对话左侧的回合圆点靠它在只加载了最近一页记录时也给得出完整的数量
// (GET /api/sessions/:id/turns)。
//
// 「什么算一次提问」必须与网页一致(web/src/lib/sessionTranscript.js 的
// visibleTranscriptMessages 加 conversationTurnScrubber.js):user 角色、不是元数据、
// 不是后台任务通知、不是 agent 间信封、不是目标续跑的隐藏上下文。
//
// 成本:每个记录文件只在第一次查询时整读一遍,之后只读新追加的部分;工具结果
// (体积最大的那些行)按角色跳过,不解析 JSON。

#include "session_storage.hpp"

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace acecode {

struct SessionTurnEntry {
    std::uint64_t position = 0;   // 提问那一行在记录文件里的字节位置,同历史接口的 message_position
    std::string id;               // 用户消息的 uuid;很旧的记录可能没有
    std::string question;         // 折成一行并截短;只带附件的提问为空
    std::string answer;           // 本轮最后一段可见回复,调用过 task_complete 时是它的总结
};

struct SessionTurnsResult {
    std::vector<SessionTurnEntry> turns;   // 旧 → 新,最多 limit 条(留最新的)
    std::size_t total = 0;                 // 会话一共有多少次提问
    std::uint64_t covered = 0;             // 已读到的文件位置;在它之后的记录不在结果里
};

// 一条记录是不是用户的一次提问。
bool is_session_turn_question(const ChatMessage& message);

class SessionTurnIndex {
public:
    SessionTurnsResult query(const std::string& jsonl_path, std::size_t limit);

private:
    struct Scan {
        std::string identity;
        std::string prefix;
        std::uint64_t offset = 0;
        std::uint64_t used = 0;
        std::vector<SessionTurnEntry> turns;
        // 最后一轮的回答已经来自 task_complete 的总结,后面的正文不再覆盖它。
        bool last_answer_is_summary = false;
    };

    static void advance(Scan& scan, const std::string& jsonl_path);
    static void consume(Scan& scan, const ChatMessage& message, std::uint64_t position);

    std::mutex mu_;
    std::uint64_t tick_ = 0;
    std::unordered_map<std::string, Scan> scans_;
};

} // namespace acecode
