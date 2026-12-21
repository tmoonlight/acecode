// 无工作区会话(侧栏「任务」分区)的目录与元数据访问。
//
// 这类会话每个一个工作目录(<数据目录>/cache/no-workspace/<id>),各自对应一个
// 项目目录(projects/<工作目录的 hash>),所以有几千个会话就有几千个目录。原来每一处
// 用到它们的地方都是「逐个目录算一次 hash(开一次句柄)、逐个目录枚举一次」,侧栏
// 每 5 秒来一次,会话上千以后磁盘就没停过。这里把三件事收在一起:
//   - 工作目录 → 存储 hash 记下来(目录存在时结果不会变);
//   - 元数据走 SidebarMetadataCache::read_scattered,每次只核对一部分目录;
//   - 按 id 找会话先直接读它自己的目录,找不到再查缓存,不再逐个目录探测。

#include "server_impl.hpp"

#include "session/archived_session_index.hpp"
#include "utils/cwd_hash.hpp"

#include <algorithm>
#include <chrono>

namespace acecode::web {

namespace {

// 缓存里没找到某个 id 时,隔多久才允许再把全部目录核对一遍。
constexpr auto kFullCheckInterval = std::chrono::seconds(10);

} // namespace

std::string WebServer::Impl::no_workspace_cache_root() const {
    if (!deps.no_workspace_cache_root.empty()) return deps.no_workspace_cache_root;
    // default_no_workspace_cache_root() 每次都要探测一次旧目录名在不在,而这个函数
    // 每算一行会话都会被调到。数据目录在进程运行期间不会换(迁移之后要重启)。
    std::lock_guard<std::mutex> lock(no_workspace_mu);
    if (no_workspace_default_root.empty()) no_workspace_default_root = default_no_workspace_cache_root();
    return no_workspace_default_root;
}

std::string WebServer::Impl::no_workspace_storage_hash(const std::string& cwd) const {
    {
        std::lock_guard<std::mutex> lock(no_workspace_mu);
        const auto found = no_workspace_hashes.find(cwd);
        if (found != no_workspace_hashes.end()) return found->second;
    }
    // 目录存在时才记:还没建出来的目录算出的是未解析形态的 hash,建出来之后可能
    // 不一样(数据目录的上级是 junction / subst 时)。
    if (auto resolved = compute_cwd_hash_if_resolved(cwd)) {
        std::lock_guard<std::mutex> lock(no_workspace_mu);
        no_workspace_hashes.emplace(cwd, *resolved);
        return *resolved;
    }
    return compute_cwd_hash(cwd);
}

std::vector<std::string> WebServer::Impl::no_workspace_project_dirs() const {
    std::vector<std::string> dirs;
    const auto cwds = list_no_workspace_session_cwds(no_workspace_cache_root());
    dirs.reserve(cwds.size());
    const auto projects = path_from_utf8(get_acecode_dir()) / "projects";
    for (const auto& cwd : cwds) {
        dirs.push_back(path_to_utf8(projects / no_workspace_storage_hash(cwd)));
    }
    return dirs;
}

std::vector<SessionMeta> WebServer::Impl::no_workspace_session_metas(bool everything) const {
    return sidebar_metadata_cache.read_scattered(no_workspace_project_dirs(), everything);
}

std::vector<SessionMeta> WebServer::Impl::no_workspace_disk_sessions() const {
    auto metas = no_workspace_session_metas();
    metas.erase(std::remove_if(metas.begin(), metas.end(),
                               [](const SessionMeta& meta) { return !meta.no_workspace; }),
                metas.end());
    return metas;
}

std::vector<SessionMeta> WebServer::Impl::archived_no_workspace_disk_sessions() const {
    // 目录清单只在索引还没补建时才需要;无工作区会话每个一个目录,列一遍不便宜。
    const Impl* self = this;
    return list_archived_no_workspace_session_metadata(
        projects_dir(), [self] { return self->no_workspace_project_dirs(); });
}

std::optional<SessionMeta>
WebServer::Impl::find_no_workspace_session_meta(const std::string& id) const {
    if (id.empty()) return std::nullopt;
    // 绝大多数无工作区会话的 meta 就在「以自己 id 命名的工作目录」对应的项目目录里。
    const auto direct_dir =
        project_dir_for_cwd(no_workspace_session_cwd(id, no_workspace_cache_root()));
    auto direct = SessionStorage::read_meta(SessionStorage::meta_path(direct_dir, id));
    if (!direct.id.empty() && direct.no_workspace) return direct;

    // 走到这里的有两种:沿用别的会话工作目录的会话(分叉出来的),以及根本不是
    // 无工作区会话的 id(调用方常常只是拿一个工作区会话来问一句)。原来在这里把全部
    // 目录逐个探一遍,几千个会话就是几千次磁盘访问。现在查缓存。
    if (auto found = cached_no_workspace_session_meta(id, false)) return found;

    // 没轮到核对的目录里可能刚被别的进程写进了这个会话:全部核对一遍再下结论。
    // 这一遍要枚举每个目录,所以限频;刚核对过又没找到,就是没有。
    {
        std::lock_guard<std::mutex> lock(no_workspace_mu);
        const auto now = std::chrono::steady_clock::now();
        if (no_workspace_full_check_done && now - no_workspace_full_check_at < kFullCheckInterval) {
            return std::nullopt;
        }
        no_workspace_full_check_done = true;
        no_workspace_full_check_at = now;
    }
    return cached_no_workspace_session_meta(id, true);
}

std::optional<SessionMeta> WebServer::Impl::cached_no_workspace_session_meta(
    const std::string& id, bool everything) const {
    for (const auto& cached : no_workspace_session_metas(everything)) {
        if (cached.id != id || !cached.no_workspace) continue;
        if (cached.cwd.empty()) return cached;
        // 缓存只用来定位,内容以磁盘上那个文件为准。
        auto fresh = SessionStorage::read_meta(
            SessionStorage::meta_path(project_dir_for_cwd(cached.cwd), id));
        if (!fresh.id.empty() && fresh.no_workspace) return fresh;
    }
    return std::nullopt;
}

} // namespace acecode::web
