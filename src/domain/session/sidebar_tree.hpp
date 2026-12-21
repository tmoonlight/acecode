#pragma once

#include "session_storage.hpp"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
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
    // 给「目录很多、每个目录只有一两个会话」的一组目录用(无工作区会话:每个会话
    // 一个目录,几千个)。read() 每次把每个目录都枚举一遍,目录上千时光枚举就是
    // 几千次磁盘访问,侧栏每 5 秒来一次。这里每次只核对一部分:
    //   - 本进程刚改过的目录(session_directory_changes.hpp)、还没有任何数据的目录:必核对;
    //   - 最近更新的那几个会话所在的目录:每次都核对(别的进程最可能在改它们);
    //   - 其余的按「最久没核对」轮着来,大约 32 次调用轮完一遍。
    // 目录不多时每次都是全部核对,和 read() 一样。结果里没轮到的目录是上次核对时
    // 的内容:别的进程对旧会话的改动最多晚一轮看到。
    // everything 为真时全部核对(找不到某个会话、要确认它确实不存在时用)。
    // 进程重启后先用落盘的那一份(启用了 set_index_dir 时),再按上面的规则逐步核对。
    // 一个缓存对象只支持一组这样的目录,它们必须在同一个上级目录下。
    std::vector<SessionMeta> read_scattered(const std::vector<std::string>& directories,
                                            bool everything = false);
    // 上一次 read_scattered 实际核对(枚举)了多少个目录。给测试和打点用。
    std::size_t last_scattered_checks();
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
        // 以下只有 read_scattered 用。
        bool checked = false;        // 本进程里核对(枚举)过
        std::uint64_t checked_tick = 0; // 第几次核对的,越小越久没核对
        std::uint64_t change_stamp = 0; // 核对时看到的本进程改动序号
        // recent() 只补读排得进前几名的文件,其余变过的文件从缓存里拿掉了还没读:
        // 这个目录的缓存不完整,read_scattered 下一次必须核对它。
        bool partial = false;
    };
    std::shared_ptr<Directory> directory(const std::string& path);
    // Re-reads only meta files whose size or mtime changed and forgets deleted
    // ones. False when the directory cannot be enumerated. Caller holds dir.mu.
    bool refresh(const std::string& path, Directory& dir);
    void load_index(const std::string& path, Directory& dir) const;
    void save_index_if_due(const std::string& path, Directory& dir) const;
    std::string index_path(const std::string& path) const;
    // 落盘索引里一条记录与缓存条目互转。记录对不上(字段缺失、类型不对)返回 false。
    static bool decode_index_entry(const nlohmann::json& record, Entry& entry);
    static bool encode_index_entry(const Entry& entry, nlohmann::json& record);
    std::string scattered_index_path() const;
    void load_scattered_index(const std::string& parent);
    void save_scattered_index_if_due(const std::vector<std::string>& directories,
                                     const std::vector<std::shared_ptr<Directory>>& slots);

    std::mutex map_mu_;              // 只保护 directories_ 这张表本身
    std::map<std::string, std::shared_ptr<Directory>> directories_;
    std::string index_dir_;

    std::mutex scattered_mu_;        // 串行化 read_scattered,并保护下面这些
    bool scattered_index_loaded_ = false;
    std::map<std::string, Entries> scattered_index_; // 落盘那份里还没被认领的目录(按目录名)
    std::set<std::string> scattered_paths_;          // 上一次调用给的目录
    std::size_t scattered_unsaved_ = 0;
    bool scattered_saved_ = false;
    std::chrono::steady_clock::time_point scattered_saved_at_{};
    std::size_t scattered_checks_ = 0;
    std::uint64_t scattered_tick_ = 0;
};

} // namespace acecode
