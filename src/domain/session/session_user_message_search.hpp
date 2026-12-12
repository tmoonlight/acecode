#pragma once

#include "platform/unique_sqlite.hpp"

#include "llm/llm_provider.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;

namespace acecode {

struct SessionMeta;

struct SessionUserMessageFileSignature {
    bool exists = false;
    std::int64_t mtime = 0;
    std::int64_t size = 0;
};

struct SearchableUserMessage {
    std::string session_id;
    int message_ordinal = 0;
    std::uint64_t message_position = 0;
    std::string message_uuid;
    std::string user_text;
    std::vector<std::string> attachment_names;
    std::string attachment_text;
    std::string search_text;
    std::string search_text_norm;
    std::string snippet_text;
};

struct SessionUserMessageSearchResult {
    std::string session_id;
    int message_ordinal = 0;
    std::uint64_t message_position = 0;
    int score = 0;
    std::string snippet;
    std::vector<std::string> matched_attachment_names;
};

bool is_searchable_visible_user_message(const ChatMessage& msg);
std::string searchable_user_message_text(const ChatMessage& msg);
std::vector<std::string> searchable_user_message_attachment_names(const ChatMessage& msg);
std::optional<SearchableUserMessage> build_searchable_user_message(
    const std::string& session_id,
    int message_ordinal,
    const ChatMessage& msg);

SessionUserMessageFileSignature session_user_message_file_signature(
    const std::string& jsonl_path);

class SessionUserMessageIndex {
public:
    explicit SessionUserMessageIndex(std::string project_dir);
    ~SessionUserMessageIndex();

    bool initialize(std::string* error = nullptr);

    bool index_appended_message(const std::string& session_id,
                                int message_ordinal,
                                const ChatMessage& msg,
                                const std::string& jsonl_path,
                                const SessionUserMessageFileSignature& before_append,
                                std::string* error = nullptr);

    // JSONL 追加了一条不含可搜索用户文本的记录(文件检查点、压缩检查点等)。
    // 追加前索引是新鲜的,就把记下的文件签名推进到追加后的状态;追加前已经
    // 过期的不动,留给下一次 index_appended_message 重建。
    // 起因(YTB 反馈「长会话里发消息半天才出来」):这些追加路径以前不更新签名,
    // 下一条消息落盘时索引判定过期,在会话锁里把整份 JSONL 重读一遍重建,
    // 会话越长越慢,重启后冷缓存一次要 18 秒。
    bool note_non_searchable_append(const std::string& session_id,
                                    const std::string& jsonl_path,
                                    const SessionUserMessageFileSignature& before_append,
                                    std::string* error = nullptr);

    // 索引记下的文件签名是否与 signature 一致(一致 = 下一次增量追加走快路径,
    // 不整份重建)。只读查询。
    bool source_is_fresh(const std::string& session_id,
                         const SessionUserMessageFileSignature& signature,
                         std::string* error = nullptr);

    bool rebuild_session(const std::string& session_id,
                         const std::string& jsonl_path,
                         const std::vector<ChatMessage>& messages,
                         std::string* error = nullptr,
                         const std::function<bool()>& should_cancel = {});

    bool rebuild_session(const std::string& session_id,
                         const std::string& jsonl_path,
                         std::string* error = nullptr,
                         const std::function<bool()>& should_cancel = {});

    bool ensure_session_indexed(const std::string& session_id,
                                const std::string& jsonl_path,
                                std::string* error = nullptr,
                                const std::function<bool()>& should_cancel = {});

    // 永久删除一个 session 的全部索引数据(消息投影 + source 签名)。
    // purge_session_files 的调用方必须同步调用它:「清除」承诺删除全部
    // 磁盘数据,用户消息全文不能残留在索引数据库里。
    bool remove_session(const std::string& session_id,
                        std::string* error = nullptr);

    // 刷新整个项目的索引:逐 session 比对签名并重建过期项;单个 session
    // 的文件级失败只记 warning 不中止(一个坏文件不能挡住整个 workspace
    // 的内容搜索)。随后对索引里 JSONL 已不存在的 session 做孤儿回收,
    // 兜住 purge 之外的删除路径(手工删文件等)。
    //
    // listed_metadata 非空时,成功返回后装着本次刷新读到的全部会话元数据
    // (与 SessionStorage::list_session_metadata 同口径;失败或取消时清空)。
    // 刷新本来就要把项目里每个 .meta.json 打开一遍,调用方需要按归档 /
    // 子会话过滤命中结果时直接复用它,不要再枚举一遍目录 —— Windows 上
    // 会话列表的成本在文件个数,全局内容搜索曾因此把每个 meta 读两遍。
    bool ensure_project_indexed(
        std::string* error = nullptr,
        const std::function<bool()>& should_cancel = {},
        std::vector<SessionMeta>* listed_metadata = nullptr);

    // A paged catalog needs every matching session. Other search surfaces
    // keep their existing bounded lookup.
    std::vector<SessionUserMessageSearchResult> catalog_matches(const std::string& query,
                                                               std::string* error);
    std::vector<SessionUserMessageSearchResult> search(const std::string& query,
                                                       int limit,
                                                       std::string* error = nullptr,
                                                       const std::function<bool()>& should_cancel = {});

private:
    std::vector<SessionUserMessageSearchResult> search_index(
        const std::string& query, int limit, std::string* error, const std::function<bool()>& should_cancel);
    bool open(std::string* error);
    bool exec(const char* sql, std::string* error);
    bool source_matches_signature(const std::string& session_id,
                                  const SessionUserMessageFileSignature& signature,
                                  std::string* error);
    bool update_source(const std::string& session_id,
                       const std::string& jsonl_path,
                       const SessionUserMessageFileSignature& signature,
                       std::string* error);
    bool upsert_searchable_message(const SearchableUserMessage& message,
                                   std::string* error);
    void prune_removed_sessions();

    std::string project_dir_;
    platform::UniqueSqlite db_;
    bool initialized_ = false;
};

} // namespace acecode
