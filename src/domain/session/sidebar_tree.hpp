#pragma once

#include "session_storage.hpp"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace acecode {

// Presentation relationships only; never modify SessionMeta::parent_session_id.
struct SidebarNode {
    std::string key;
    std::string session_id;
    bool scheduled = false;
    bool group = false;
    std::string loop_id;
    std::string parent;
    std::vector<std::string> children;
};

struct SidebarTree {
    std::map<std::string, SidebarNode> nodes;
    std::vector<std::string> roots;
};

SidebarTree build_sidebar_tree(const nlohmann::json& sessions,
                               const nlohmann::json& layout);
bool move_sidebar_node(SidebarTree& tree, nlohmann::json& layout,
                       const std::string& source, const std::string& target,
                       const std::string& placement, std::string& error);
// All sources move in caller order, or neither tree nor layout is changed.
bool move_sidebar_nodes(SidebarTree& tree, nlohmann::json& layout,
                        const std::vector<std::string>& sources, const std::string& target,
                        const std::string& placement, std::string& error);
nlohmann::json read_sidebar_layout(const std::filesystem::path& path);
bool write_sidebar_layout(const std::filesystem::path& path,
                          const nlohmann::json& layout, std::string& error);

// One project directory to look for sessions in, and the workspace its records
// are reported under.
struct SessionDirectoryScope {
    std::string project_dir;
    std::string workspace_hash;     // Empty for a no-workspace session directory.
    bool no_workspace_only = false; // Keep only records flagged no_workspace.
};

struct RecentSession {
    SessionMeta meta;
    std::string workspace_hash; // Empty when the session belongs to no workspace.
};

// Owned by the Web server. Thread-safe: each directory has its own lock, so a
// slow first read of one project never makes another project's list wait, and two
// callers asking for the same directory read its files once.
// Directory enumeration is cheap relative to repeatedly parsing every meta file.
class SidebarMetadataCache {
public:
    SidebarMetadataCache() = default;
    // 非空时,会话多的目录把读到的 meta 另存一份到 index_dir(一个目录一个文件),
    // 下次进程启动先读这一个文件、只重读变过的 meta。见 docs/sidebar-cold-start.md。
    // 必须在第一次 read() / recent() 之前调用。
    void set_index_dir(std::string index_dir);

    std::vector<SessionMeta> read(const std::vector<std::string>& directories);
    // 这些目录里最近更新的 limit 条顶层、未归档会话(按 updated_at,缺省取
    // created_at)。与 read() 共用同一份缓存:侧栏已经读过的 meta 不再打开;没读过
    // 的按文件修改时间从新到旧补读,读到不可能再排进前 limit 条为止,其余留给
    // read()。只复制选中的那几条。同一个目录列多次只看第一次;accept 返回 false
    // 的记录不占名额。
    std::vector<RecentSession> recent(
        const std::vector<SessionDirectoryScope>& scopes, std::size_t limit,
        const std::function<bool(const SessionMeta&, const std::string& workspace_hash)>& accept = {});
private:
    struct Entry {
        std::filesystem::file_time_type modified;
        std::uintmax_t size = 0;
        SessionMeta meta;
        // meta 文件的原文,只在启用落盘索引时保留。索引存的是原文而不是解码后的
        // 字段:旧版本不认识的字段也原样留着,换一个版本读索引不会丢东西。
        std::string raw;
    };
    using Entries = std::map<std::string, Entry>;
    struct Directory {
        std::mutex mu;               // 串行化这一个目录的刷新与读取
        Entries entries;
        bool index_loaded = false;   // 已经尝试过读落盘的那份
        std::size_t unsaved = 0;     // 上次落盘之后又重读了多少个 meta
        std::chrono::steady_clock::time_point saved_at{};
    };
    std::shared_ptr<Directory> directory(const std::string& path);
    // Re-reads only meta files whose size or mtime changed and forgets deleted
    // ones. False when the directory cannot be enumerated. Caller holds dir.mu.
    bool refresh(const std::string& path, Directory& dir);
    void load_index(const std::string& path, Directory& dir) const;
    void save_index_if_due(const std::string& path, Directory& dir) const;
    std::string index_path(const std::string& path) const;

    std::mutex map_mu_;              // 只保护 directories_ 这张表本身
    std::map<std::string, std::shared_ptr<Directory>> directories_;
    std::string index_dir_;
};

} // namespace acecode
