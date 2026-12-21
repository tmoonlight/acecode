#include "skill_scan_cache.hpp"

#include "skill_loader.hpp"
#include "utils/utf8_path.hpp"

#include <atomic>
#include <chrono>
#include <mutex>
#include <utility>

namespace fs = std::filesystem;

namespace acecode {

namespace {

// 文件系统时间戳有粒度(FAT 是 2 秒,部分网络盘 1 秒):文件刚改完就被解析,之后在
// 同一个 tick 里又被改成一样大小的内容,靠(修改时间, 大小)认不出来。所以只有
// 「解析那一刻文件已经静置了这么久」的结果才算数,之前的每次都重新解析。
constexpr auto kSettleWindow = std::chrono::seconds(3);
// 扫描根的个数上限。正常使用是十几个;超过说明有调用方在不停换根(测试里的临时
// 目录),整表清掉重来比挑着淘汰简单,也不影响正确性。
constexpr std::size_t kMaxRoots = 512;

struct ParsedSkill {
    SkillFileStamp stamp;
    bool settled = false;
    std::optional<SkillMetadata> skill; // nullopt:读得出来但不是可用的技能
};

using RootEntries = std::unordered_map<std::string, ParsedSkill>;

struct ParseCache {
    std::mutex mu;
    std::unordered_map<std::string, RootEntries> roots;
};

ParseCache& parse_cache() {
    static ParseCache cache;
    return cache;
}

std::atomic<std::uint64_t> g_parse_count{0};
std::atomic<std::uint64_t> g_walk_count{0};

thread_local SkillScanScope* t_scope = nullptr;

} // namespace

std::optional<SkillMetadata> load_skill_cached(const fs::path& dir,
                                               const fs::path& scan_root,
                                               const SkillFileStamp& stamp) {
    const fs::path skill_md = dir / "SKILL.md";
    const std::string root_key = path_to_utf8(scan_root);
    const std::string file_key = path_to_utf8(skill_md);
    auto& cache = parse_cache();
    {
        std::lock_guard<std::mutex> lock(cache.mu);
        const auto root = cache.roots.find(root_key);
        if (root != cache.roots.end()) {
            const auto found = root->second.find(file_key);
            if (found != root->second.end() && found->second.settled &&
                found->second.stamp.modified == stamp.modified &&
                found->second.stamp.size == stamp.size) {
                return found->second.skill;
            }
        }
    }

    // 解析在锁外做:它要读文件,不能让别的线程的查询等磁盘。
    bool unreadable = false;
    auto skill = parse_skill_file(skill_md, dir, scan_root, &unreadable);
    g_parse_count.fetch_add(1, std::memory_order_relaxed);
    // 读不出来多半是一时被占用(同步盘、杀毒软件),不能记成「不是技能」。
    if (unreadable) return skill;

    const auto now = fs::file_time_type::clock::now();
    ParsedSkill parsed;
    parsed.stamp = stamp;
    parsed.settled = stamp.modified <= now && now - stamp.modified >= kSettleWindow;
    parsed.skill = skill;
    {
        std::lock_guard<std::mutex> lock(cache.mu);
        if (cache.roots.size() >= kMaxRoots && cache.roots.find(root_key) == cache.roots.end()) {
            cache.roots.clear();
        }
        cache.roots[root_key][file_key] = std::move(parsed);
    }
    return skill;
}

std::optional<SkillMetadata> load_skill_cached(const fs::path& dir,
                                               const fs::path& scan_root) {
    std::error_code ec;
    const fs::directory_entry entry(dir / "SKILL.md", ec);
    if (ec || !entry.is_regular_file(ec) || ec) return std::nullopt;
    SkillFileStamp stamp;
    stamp.modified = entry.last_write_time(ec);
    if (ec) return load_skill_from_dir(dir, scan_root);
    stamp.size = entry.file_size(ec);
    if (ec) return load_skill_from_dir(dir, scan_root);
    return load_skill_cached(dir, scan_root, stamp);
}

void retain_cached_skills(const fs::path& scan_root,
                          const std::unordered_set<std::string>& seen) {
    auto& cache = parse_cache();
    std::lock_guard<std::mutex> lock(cache.mu);
    const auto root = cache.roots.find(path_to_utf8(scan_root));
    if (root == cache.roots.end()) return;
    for (auto it = root->second.begin(); it != root->second.end();) {
        if (seen.count(it->first) == 0) it = root->second.erase(it);
        else ++it;
    }
    if (root->second.empty()) cache.roots.erase(root);
}

std::uint64_t skill_file_parse_count() {
    return g_parse_count.load(std::memory_order_relaxed);
}

std::uint64_t skill_root_walk_count() {
    return g_walk_count.load(std::memory_order_relaxed);
}

void note_skill_root_walk() {
    g_walk_count.fetch_add(1, std::memory_order_relaxed);
}

void clear_skill_parse_cache() {
    auto& cache = parse_cache();
    std::lock_guard<std::mutex> lock(cache.mu);
    cache.roots.clear();
}

SkillScanScope::SkillScanScope() : outer_(t_scope) {
    if (!outer_) t_scope = this;
}

SkillScanScope::~SkillScanScope() {
    if (t_scope == this) t_scope = nullptr;
}

SkillScanScope* SkillScanScope::current() {
    return t_scope;
}

const std::vector<SkillMetadata>* SkillScanScope::find(const std::string& key) const {
    const auto found = results_.find(key);
    return found == results_.end() ? nullptr : &found->second;
}

const std::vector<SkillMetadata>& SkillScanScope::store(std::string key,
                                                         std::vector<SkillMetadata> skills) {
    return results_[std::move(key)] = std::move(skills);
}

} // namespace acecode
