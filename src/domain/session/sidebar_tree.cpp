#include "sidebar_tree.hpp"

#include "session_directory_changes.hpp"
#include "utils/atomic_file.hpp"
#include "utils/paths.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <memory>
#include <mutex>
#include <queue>
#include <set>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace acecode {
namespace {
using nlohmann::json;

std::string field(const json& object, const char* name) {
    auto it = object.find(name);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

const json& object_field(const json& object, const char* name) {
    static const json empty = json::object();
    auto it = object.find(name);
    return it != object.end() && it->is_object() ? *it : empty;
}

void erase_key(std::vector<std::string>& keys, const std::string& key) {
    keys.erase(std::remove(keys.begin(), keys.end(), key), keys.end());
}

} // namespace

SidebarTree build_sidebar_tree(const json& sessions, const json& layout) {
    SidebarTree tree;
    const auto& parents = object_field(layout, "parents");
    const auto& orders = object_field(layout, "orders");
    std::map<std::string, json> records;
    std::map<std::string, std::string> groups;
    std::map<std::string, std::string> legacy_groups;
    std::set<std::string> known_loops;
    if (!sessions.is_array()) return tree;
    for (const auto& session : sessions) {
        const auto id = field(session, "id");
        if (id.empty()) continue;
        const auto key = "session:" + id;
        records[key] = session;
        const auto loop = field(object_field(session, "loop_execution"), "loop_id");
        tree.nodes[key] = SidebarNode{key, id, !loop.empty(), false, loop, {}, {}};
        if (!loop.empty()) known_loops.insert(loop);
    }
    for (const auto& [key, value] : parents.items()) {
        if (!value.is_string()) continue;
        const auto parent = value.get<std::string>();
        if (parent.rfind("loop:", 0) == 0 && known_loops.count(parent.substr(5))) {
            groups[parent] = parent.substr(5);
        } else if (parent.rfind("session:", 0) == 0 || parent.rfind("group:", 0) == 0) {
            const auto anchor_key = parent.rfind("group:", 0) == 0 ? "session:" + parent.substr(6) : parent;
            const auto anchor = tree.nodes.find(anchor_key);
            if (anchor == tree.nodes.end() || !anchor->second.scheduled) continue;
            const auto group_key = "group:" + anchor->second.session_id;
            groups[group_key] = anchor->second.loop_id;
            if (parent == anchor_key) legacy_groups[anchor_key] = group_key;
        }
    }
    for (auto& [key, node] : tree.nodes) {
        // An explicit empty parent remains detached across future executions.
        if (legacy_groups.count(key)) node.parent = legacy_groups.at(key);
        else if (parents.contains(key)) {
            node.parent = field(parents, key.c_str());
            if (legacy_groups.count(node.parent)) node.parent = legacy_groups.at(node.parent);
            if (!groups.count(node.parent)) node.parent.clear();
        } else if (node.scheduled) {
            node.parent = "loop:" + node.loop_id;
            groups[node.parent] = node.loop_id;
        }
    }
    for (const auto& [key, loop] : groups) {
        tree.nodes[key] = SidebarNode{key, {}, true, true, loop, {}, {}};
    }
    for (const auto& [key, node] : tree.nodes) {
        if (!node.parent.empty()) tree.nodes.at(node.parent).children.push_back(key);
    }
    const auto newer = [&records](const std::string& a, const std::string& b, const char* clock) {
        const auto at = field(records.at(a), clock);
        const auto bt = field(records.at(b), clock);
        return at != bt ? at > bt : a > b;
    };
    for (auto it = tree.nodes.begin(); it != tree.nodes.end();) {
        auto& node = it->second;
        if (node.group) {
            if (node.children.empty()) { it = tree.nodes.erase(it); continue; }
            auto latest = node.children.front();
            for (const auto& child : node.children) {
                if (newer(child, latest, "created_at")) latest = child;
            }
            node.session_id = tree.nodes.at(latest).session_id;
            records[node.key] = records.at(latest);
        }
        if (node.parent.empty()) tree.roots.push_back(node.key);
        ++it;
    }
    const auto sort_keys = [&](std::vector<std::string>& keys, const std::string& parent, const char* clock) {
        std::unordered_map<std::string, std::size_t> ranks;
        auto it = orders.find(parent);
        if (it == orders.end()) {
            for (const auto& [old_key, group_key] : legacy_groups) {
                if (group_key == parent) { it = orders.find(old_key); break; }
            }
        }
        if (it != orders.end() && it->is_array()) {
            for (const auto& raw : *it) if (raw.is_string()) {
                auto key = raw.get<std::string>();
                if (parent.empty() && legacy_groups.count(key)) key = legacy_groups.at(key);
                ranks.emplace(key, ranks.size());
            }
        }
        std::sort(keys.begin(), keys.end(), [&](const auto& a, const auto& b) {
            const auto ar = ranks.find(a), br = ranks.find(b);
            if (ar != ranks.end() && br != ranks.end()) return ar->second < br->second;
            if ((ar == ranks.end()) != (br == ranks.end())) return ar == ranks.end();
            return newer(a, b, clock);
        });
    };
    sort_keys(tree.roots, "", "updated_at");
    for (auto& [key, node] : tree.nodes) sort_keys(node.children, key, "created_at");
    return tree;
}

bool move_sidebar_node(SidebarTree& tree, json& layout,
                       const std::string& source, const std::string& target,
                       const std::string& placement, std::string& error) {
    error.clear();
    if (source == target || !tree.nodes.count(source) || !tree.nodes.count(target)) {
        error = "SIDEBAR_TARGET_CHANGED";
        return false;
    }
    if (placement != "inside" && placement != "before" && placement != "after") {
        error = "SIDEBAR_INVALID_PLACEMENT";
        return false;
    }
    auto& from = tree.nodes.at(source);
    const auto& to = tree.nodes.at(target);
    auto parent = placement == "inside" ? target : to.parent;
    if ((placement == "inside" && !to.parent.empty()) || parent == source ||
        (!parent.empty() && (from.group || !from.children.empty()))) {
        error = "SIDEBAR_TWO_LEVELS_ONLY";
        return false;
    }
    if (!parent.empty() && !tree.nodes.at(parent).scheduled) {
        error = "SIDEBAR_SCHEDULED_PARENT_ONLY";
        return false;
    }
    if (placement == "inside" && !to.group) {
        // A detached scheduled session becomes a group header plus its own
        // real session row. The stable group key also migrates legacy layouts.
        parent = "group:" + to.session_id;
        if (!tree.nodes.count(parent)) {
            tree.nodes[parent] = SidebarNode{parent, to.session_id, true, true, to.loop_id, {}, {}};
            std::replace(tree.roots.begin(), tree.roots.end(), target, parent);
        } else erase_key(tree.roots, target);
        tree.nodes.at(target).parent = parent;
        tree.nodes.at(parent).children.push_back(target);
    }
    auto& old_siblings = from.parent.empty() ? tree.roots : tree.nodes.at(from.parent).children;
    erase_key(old_siblings, source);
    auto& siblings = parent.empty() ? tree.roots : tree.nodes.at(parent).children;
    auto position = placement == "inside" ? siblings.end() : std::find(siblings.begin(), siblings.end(), target);
    if (position != siblings.end() && placement == "after") ++position;
    siblings.insert(position, source);
    from.parent = parent;
    if (!layout.is_object()) layout = json::object();
    if (!layout.contains("parents") || !layout["parents"].is_object()) layout["parents"] = json::object();
    if (!layout.contains("orders") || !layout["orders"].is_object()) layout["orders"] = json::object();
    // Archived members may be absent from this tree but still carry a legacy
    // parent key. Normalize those too, or they would reattach a detached anchor.
    for (auto& entry : layout["parents"].items()) {
        if (!entry.value().is_string()) continue;
        const auto old_parent = entry.value().get<std::string>();
        if (old_parent.rfind("session:", 0) != 0) continue;
        const auto group_key = "group:" + old_parent.substr(8);
        if (tree.nodes.count(group_key) && tree.nodes.at(group_key).group) entry.value() = group_key;
    }
    layout["version"] = 2;
    layout["orders"][""] = tree.roots;
    for (const auto& [key, node] : tree.nodes) {
        if (node.group) layout["orders"][key] = node.children;
        else layout["parents"][key] = node.parent;
    }
    return true;
}

bool move_sidebar_nodes(SidebarTree& tree, json& layout,
                        const std::vector<std::string>& sources, const std::string& target,
                        const std::string& placement, std::string& error) {
    error.clear();
    const std::set<std::string> selected(sources.begin(), sources.end());
    if (sources.empty() || selected.size() != sources.size() || selected.count(target)) {
        error = "SIDEBAR_TARGET_CHANGED";
        return false;
    }
    for (const auto& source : sources) {
        const auto found = tree.nodes.find(source);
        if (found == tree.nodes.end() || selected.count(found->second.parent)) {
            error = "SIDEBAR_TARGET_CHANGED";
            return false;
        }
    }
    auto next_tree = tree;
    auto next_layout = layout;
    auto ordered = sources;
    if (placement == "after") std::reverse(ordered.begin(), ordered.end());
    auto receiver = target;
    for (const auto& source : ordered) {
        if (!move_sidebar_node(next_tree, next_layout, source, receiver, placement, error)) return false;
        // The first insertion can turn a detached scheduled session into a
        // manual group. Remaining insertions must address that new group.
        if (placement == "inside") receiver = next_tree.nodes.at(source).parent;
    }
    tree = std::move(next_tree);
    layout = std::move(next_layout);
    return true;
}

json read_sidebar_layout(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return json::object();
    auto result = json::parse(input, nullptr, false);
    return result.is_object() ? result : json::object();
}

bool write_sidebar_layout(const std::filesystem::path& path, const json& layout, std::string& error) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) { error = ec.message(); return false; }
    if (atomic_write_file(path_to_utf8(path), layout.dump(2) + "\n", false, true)) return true;
    error = "failed to atomically save sidebar layout";
    return false;
}

namespace {

// 落盘的那份只对会话多的目录才值得:小目录直接读 meta 文件也就几次 IO。
constexpr std::size_t kIndexMinEntries = 32;
// 攒够这么多个重读过的 meta,或距上次落盘超过这么久,才重写一次。
constexpr std::size_t kIndexSaveBatch = 16;
constexpr auto kIndexSaveInterval = std::chrono::minutes(5);
// 刚改过的文件不记进落盘的那份:文件系统时间戳有粒度,同一个 tick 内再写一次、
// 大小又没变时,靠(修改时间, 大小)认不出来。进程内缓存一直带着这个假设,落盘之后
// 它会跨进程保留,所以这段时间内动过的文件留给下次启动重读。
constexpr auto kIndexFreshWindow = std::chrono::seconds(2);
constexpr int kIndexVersion = 1;

// read_scattered:最近更新的这么多个会话所在的目录每次都核对。
constexpr std::size_t kScatteredRecent = 32;
// 其余目录大约这么多次调用轮完一遍,但每次至少核对 kScatteredMinBudget 个
// (目录不多时就是每次全部核对)。
constexpr std::size_t kScatteredRounds = 32;
constexpr std::size_t kScatteredMinBudget = 64;
constexpr const char* kScatteredIndexName = "scattered-sessions.json";

bool is_meta_filename(const std::string& name) {
    return name.size() >= 10 && name.compare(name.size() - 10, 10, ".meta.json") == 0;
}

// 修改时间在索引里记成文件时钟的原始计数(各平台单位、起点不同,只在同一台机器上
// 比较相等)。统一收成 64 位:libc++ 的计数是 128 位整数,JSON 存不了;现实中的
// 时间在三个标准库里都落在 64 位以内。
std::int64_t index_stamp(std::filesystem::file_time_type time) {
    return static_cast<std::int64_t>(time.time_since_epoch().count());
}

std::filesystem::file_time_type from_index_stamp(std::int64_t stamp) {
    using Duration = std::filesystem::file_time_type::duration;
    return std::filesystem::file_time_type(Duration(static_cast<Duration::rep>(stamp)));
}

} // namespace

void SidebarMetadataCache::set_index_dir(std::string index_dir) {
    index_dir_ = std::move(index_dir);
}

std::shared_ptr<SidebarMetadataCache::Directory> SidebarMetadataCache::directory(const std::string& path) {
    std::lock_guard<std::mutex> lock(map_mu_);
    auto& slot = directories_[path];
    if (!slot) slot = std::make_shared<Directory>();
    return slot;
}

std::string SidebarMetadataCache::index_path(const std::string& path) const {
    if (index_dir_.empty()) return {};
    const auto name = path_to_utf8(path_from_utf8(path).filename());
    if (name.empty()) return {};
    return path_to_utf8(path_from_utf8(index_dir_) / (name + ".json"));
}

// 落盘的那份只是缓存:任何一处对不上(版本、目录、字段类型)就整份不用,
// 每个条目还要在 refresh() 里和目录枚举出来的(修改时间, 大小)对上才算数。
void SidebarMetadataCache::load_index(const std::string& path, Directory& dir) const {
    const auto file = index_path(path);
    if (file.empty()) return;
    std::ifstream input(path_from_utf8(file), std::ios::binary);
    if (!input) return;
    Entries loaded;
    try {
        const auto document = json::parse(input);
        if (!document.is_object() || document.value("version", 0) != kIndexVersion
            || document.value("directory", std::string{}) != path) return;
        for (const auto& [name, record] : document.at("files").items()) {
            if (!is_meta_filename(name)) continue;
            Entry entry;
            if (!decode_index_entry(record, entry)) continue;
            loaded.emplace(name, std::move(entry));
        }
    } catch (const json::exception&) {
        return;
    }
    dir.entries = std::move(loaded);
    dir.saved_at = std::chrono::steady_clock::now();
}

bool SidebarMetadataCache::decode_index_entry(const json& record, Entry& entry) {
    entry.modified = from_index_stamp(record.at("modified").get<std::int64_t>());
    entry.size = record.at("size").get<std::uintmax_t>();
    const auto& raw = record.at("meta");
    if (!raw.is_object()) return false;
    entry.meta = SessionStorage::meta_from_json(raw);
    entry.raw = raw.dump(-1, ' ', false, json::error_handler_t::replace);
    return true;
}

bool SidebarMetadataCache::encode_index_entry(const Entry& entry, json& record) {
    // 存原文(解析成 JSON 对象嵌进去)。读不出来的文件不进索引,每次启动重读一个。
    auto raw = json::parse(entry.raw, nullptr, false);
    if (!raw.is_object()) return false;
    record = {{"modified", index_stamp(entry.modified)}, {"size", entry.size},
              {"meta", std::move(raw)}};
    return true;
}

void SidebarMetadataCache::save_index_if_due(const std::string& path, Directory& dir) const {
    if (dir.unsaved == 0 || dir.entries.size() < kIndexMinEntries) return;
    const auto file = index_path(path);
    if (file.empty()) return;
    const auto now = std::chrono::steady_clock::now();
    const bool never_saved = dir.saved_at == std::chrono::steady_clock::time_point{};
    if (!never_saved && dir.unsaved < kIndexSaveBatch && now - dir.saved_at < kIndexSaveInterval) return;
    const auto fresh_after = std::filesystem::file_time_type::clock::now() - kIndexFreshWindow;
    json files = json::object();
    std::size_t skipped = 0;
    for (const auto& [name, entry] : dir.entries) {
        if (entry.modified > fresh_after) { ++skipped; continue; }
        json record;
        if (encode_index_entry(entry, record)) files[name] = std::move(record);
    }
    const json document = {{"version", kIndexVersion}, {"directory", path}, {"files", std::move(files)}};
    std::error_code ec;
    std::filesystem::create_directories(path_from_utf8(index_dir_), ec);
    // 写不进去(只读盘、盘满)不影响列表,只是下次启动还得整读;等下一批再试。
    atomic_write_file(file, document.dump(-1, ' ', false, json::error_handler_t::replace), false, true);
    // 这次没记进去的(太新的)文件仍算欠着,过了新鲜窗口后的某次刷新再补写。
    dir.unsaved = skipped;
    dir.saved_at = now;
}

bool SidebarMetadataCache::refresh(const std::string& path, Directory& dir) {
    if (!dir.index_loaded) {
        dir.index_loaded = true;
        if (dir.entries.empty()) load_index(path, dir);
    }
    std::set<std::string> seen;
    std::error_code ec;
    std::filesystem::directory_iterator iterator(path_from_utf8(path), ec);
    if (ec) return false;
    for (const std::filesystem::directory_iterator end; iterator != end; iterator.increment(ec)) {
        const auto& file = *iterator;
        const auto name = path_to_utf8(file.path().filename());
        if (!is_meta_filename(name)) continue;
        std::error_code file_ec;
        const auto modified = file.last_write_time(file_ec);
        if (file_ec) continue;
        const auto size = file.file_size(file_ec);
        if (file_ec) continue;
        seen.insert(name);
        const auto found = dir.entries.find(name);
        if (found == dir.entries.end() || found->second.modified != modified || found->second.size != size) {
            std::string raw;
            auto meta = SessionStorage::read_meta(path_to_utf8(file.path()), nullptr,
                                                  index_dir_.empty() ? nullptr : &raw);
            dir.entries[name] = Entry{modified, size, std::move(meta), std::move(raw)};
            ++dir.unsaved;
        }
    }
    // 枚举中途出错时只看到了一部分文件:按它删缓存会把没轮到的会话当成已删除。
    if (ec) return false;
    for (auto it = dir.entries.begin(); it != dir.entries.end();) {
        if (!seen.count(it->first)) {
            it = dir.entries.erase(it);
            ++dir.unsaved;
        } else {
            ++it;
        }
    }
    dir.partial = false;
    save_index_if_due(path, dir);
    return true;
}

std::string SidebarMetadataCache::scattered_index_path() const {
    if (index_dir_.empty()) return {};
    return path_to_utf8(path_from_utf8(index_dir_) / kScatteredIndexName);
}

// 和单目录的那份一样只是缓存:对不上就整份不用。不同的是这里的条目会先被拿来用、
// 之后才轮到核对(见 read_scattered),所以最近更新的会话总是第一批核对。
void SidebarMetadataCache::load_scattered_index(const std::string& parent) {
    const auto file = scattered_index_path();
    if (file.empty()) return;
    std::ifstream input(path_from_utf8(file), std::ios::binary);
    if (!input) return;
    std::map<std::string, Entries> loaded;
    try {
        const auto document = json::parse(input);
        if (!document.is_object() || document.value("version", 0) != kIndexVersion
            || document.value("parent", std::string{}) != parent) return;
        for (const auto& [directory, files] : document.at("directories").items()) {
            if (!files.is_object()) continue;
            Entries entries;
            for (const auto& [name, record] : files.items()) {
                if (!is_meta_filename(name)) continue;
                Entry entry;
                if (!decode_index_entry(record, entry)) continue;
                entries.emplace(name, std::move(entry));
            }
            if (!entries.empty()) loaded.emplace(directory, std::move(entries));
        }
    } catch (const json::exception&) {
        return;
    }
    scattered_index_ = std::move(loaded);
    // 刚读进来的这份就算存过了:启动后的头几个小改动不值得马上把整份重写一遍。
    scattered_saved_ = true;
    scattered_saved_at_ = std::chrono::steady_clock::now();
}

void SidebarMetadataCache::save_scattered_index_if_due(
    const std::vector<std::string>& directories,
    const std::vector<std::shared_ptr<Directory>>& slots) {
    if (scattered_unsaved_ == 0 || directories.empty()) return;
    const auto file = scattered_index_path();
    if (file.empty()) return;
    const auto now = std::chrono::steady_clock::now();
    if (scattered_saved_ && now - scattered_saved_at_ < kIndexSaveInterval) return;
    const auto fresh_after = std::filesystem::file_time_type::clock::now() - kIndexFreshWindow;
    json listed = json::object();
    std::size_t skipped = 0;
    for (std::size_t index = 0; index < directories.size(); ++index) {
        auto& dir = *slots[index];
        std::lock_guard<std::mutex> lock(dir.mu);
        json files = json::object();
        for (const auto& [name, entry] : dir.entries) {
            if (entry.modified > fresh_after) { ++skipped; continue; }
            json record;
            if (encode_index_entry(entry, record)) files[name] = std::move(record);
        }
        if (files.empty()) continue;
        listed[path_to_utf8(path_from_utf8(directories[index]).filename())] = std::move(files);
    }
    const json document = {
        {"version", kIndexVersion},
        {"parent", path_to_utf8(path_from_utf8(directories.front()).parent_path())},
        {"directories", std::move(listed)},
    };
    std::error_code ec;
    std::filesystem::create_directories(path_from_utf8(index_dir_), ec);
    // 写不进去不影响列表,只是下次启动要逐个目录重读;等下一个间隔再试。
    atomic_write_file(file, document.dump(-1, ' ', false, json::error_handler_t::replace), false, true);
    scattered_unsaved_ = skipped;
    scattered_saved_ = true;
    scattered_saved_at_ = now;
}

std::size_t SidebarMetadataCache::last_scattered_checks() {
    std::lock_guard<std::mutex> serial(scattered_mu_);
    return scattered_checks_;
}

std::vector<SessionMeta> SidebarMetadataCache::read_scattered(
    const std::vector<std::string>& directories, bool everything) {
    std::lock_guard<std::mutex> serial(scattered_mu_);
    scattered_checks_ = 0;
    if (!scattered_index_loaded_ && !directories.empty() && !index_dir_.empty()) {
        scattered_index_loaded_ = true;
        load_scattered_index(path_to_utf8(path_from_utf8(directories.front()).parent_path()));
    }

    std::vector<std::shared_ptr<Directory>> slots;
    slots.reserve(directories.size());
    std::set<std::string> current(directories.begin(), directories.end());
    {
        std::lock_guard<std::mutex> lock(map_mu_);
        // 上次有、这次没有的目录:会话已经删掉了,缓存跟着丢。
        for (const auto& path : scattered_paths_) {
            if (current.count(path) == 0) directories_.erase(path);
        }
        for (const auto& path : directories) {
            auto& slot = directories_[path];
            if (!slot) slot = std::make_shared<Directory>();
            slots.push_back(slot);
        }
    }
    scattered_paths_ = std::move(current);

    // 没被列进「必须核对」的目录:先按最近更新挑几个,再按最久没核对挑一批。
    struct Waiting {
        std::size_t index = 0;
        bool checked = false;
        std::uint64_t tick = 0;
        std::string newest;
    };
    std::vector<std::size_t> selected;
    std::vector<Waiting> waiting;
    std::vector<std::uint64_t> stamps(directories.size(), 0);
    for (std::size_t index = 0; index < directories.size(); ++index) {
        auto& dir = *slots[index];
        stamps[index] = session_directory_change_stamp(directories[index]);
        std::lock_guard<std::mutex> lock(dir.mu);
        if (!dir.index_loaded) {
            // 小目录没有单独的落盘索引,这里认领合存的那一份里属于它的条目。
            dir.index_loaded = true;
            if (dir.entries.empty() && !scattered_index_.empty()) {
                const auto saved = scattered_index_.find(
                    path_to_utf8(path_from_utf8(directories[index]).filename()));
                if (saved != scattered_index_.end()) {
                    dir.entries = std::move(saved->second);
                    scattered_index_.erase(saved);
                }
            }
        }
        if (everything || dir.partial || (!dir.checked && dir.entries.empty())
            || stamps[index] != dir.change_stamp) {
            selected.push_back(index);
            continue;
        }
        Waiting item{index, dir.checked, dir.checked_tick, {}};
        for (const auto& [name, entry] : dir.entries) {
            const auto& stamp = entry.meta.updated_at.empty() ? entry.meta.created_at
                                                              : entry.meta.updated_at;
            if (stamp > item.newest) item.newest = stamp;
        }
        waiting.push_back(std::move(item));
    }
    scattered_index_.clear(); // 没被认领的是已经不存在的目录

    const auto recent = std::min(kScatteredRecent, waiting.size());
    std::partial_sort(waiting.begin(), waiting.begin() + static_cast<std::ptrdiff_t>(recent),
                      waiting.end(), [](const Waiting& a, const Waiting& b) {
                          if (a.newest != b.newest) return a.newest > b.newest;
                          return a.index < b.index;
                      });
    const auto budget = std::min(
        waiting.size() - recent,
        std::max(kScatteredMinBudget, (directories.size() + kScatteredRounds - 1) / kScatteredRounds));
    const auto rest = waiting.begin() + static_cast<std::ptrdiff_t>(recent);
    std::partial_sort(rest, rest + static_cast<std::ptrdiff_t>(budget), waiting.end(),
                      [](const Waiting& a, const Waiting& b) {
                          if (a.checked != b.checked) return !a.checked;
                          if (a.tick != b.tick) return a.tick < b.tick;
                          return a.index < b.index;
                      });
    for (std::size_t item = 0; item < recent + budget; ++item) selected.push_back(waiting[item].index);

    for (const auto index : selected) {
        auto& dir = *slots[index];
        std::lock_guard<std::mutex> lock(dir.mu);
        const auto unsaved_before = dir.unsaved;
        if (!refresh(directories[index], dir)) {
            // 目录不在了(会话被删、或者项目目录还没建出来):缓存里的内容不能再用。
            std::error_code ec;
            if (!std::filesystem::exists(path_from_utf8(directories[index]), ec) && !ec
                && !dir.entries.empty()) {
                dir.entries.clear();
                ++dir.unsaved;
            }
        }
        if (dir.unsaved > unsaved_before) scattered_unsaved_ += dir.unsaved - unsaved_before;
        dir.checked = true;
        dir.checked_tick = ++scattered_tick_;
        dir.change_stamp = stamps[index];
        ++scattered_checks_;
    }

    std::vector<SessionMeta> result;
    result.reserve(directories.size());
    for (const auto& slot : slots) {
        std::lock_guard<std::mutex> lock(slot->mu);
        for (const auto& [name, entry] : slot->entries) {
            if (!entry.meta.id.empty()) result.push_back(entry.meta);
        }
    }
    save_scattered_index_if_due(directories, slots);
    return result;
}

std::vector<SessionMeta> SidebarMetadataCache::read(const std::vector<std::string>& directories) {
    std::vector<SessionMeta> result;
    for (const auto& path : directories) {
        const auto dir = directory(path);
        std::lock_guard<std::mutex> lock(dir->mu);
        if (!refresh(path, *dir)) continue;
        for (const auto& [name, entry] : dir->entries) {
            if (!entry.meta.id.empty()) result.push_back(entry.meta);
        }
    }
    return result;
}

namespace {

// 文件修改时间换成与 updated_at 同格式(UTC、精确到秒)的字符串,好直接比较。
// 多算 2 秒,容忍文件系统时间戳的粒度和取整。
std::string utc_stamp_upper_bound(std::filesystem::file_time_type modified) {
    const auto seconds = static_cast<std::time_t>(
        SessionStorage::file_time_ticks_to_unix_ms(modified.time_since_epoch().count()) / 1000 + 2);
    std::tm tm_buf{};
#ifdef _WIN32
    gmtime_s(&tm_buf, &seconds);
#else
    gmtime_r(&seconds, &tm_buf);
#endif
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                  tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                  tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
    return buffer;
}

// 一次「最近会话」查询的入选状态。候选只记指针(指向缓存条目和 scopes,本次调用
// 内有效):目录多、会话上千时,整条复制比挑出最新几条贵得多。
struct RecentSelection {
    struct Candidate {
        const std::string* stamp;
        const SessionMeta* meta;
        const std::string* workspace_hash;
    };
    std::size_t limit;
    const std::function<bool(const SessionMeta&, const std::string&)>& accept;
    std::vector<Candidate> candidates;
    std::set<std::pair<std::string_view, std::string_view>> seen;
    // 目前最新的 limit 个时间戳,最旧的在堆顶。
    std::priority_queue<std::string_view, std::vector<std::string_view>,
                        std::greater<std::string_view>> newest;

    void consider(const SessionMeta& meta, const SessionDirectoryScope& scope) {
        static const std::string no_workspace_hash;
        if (meta.id.empty() || meta.archived || !meta.parent_session_id.empty()) return;
        if (scope.no_workspace_only && !meta.no_workspace) return;
        const auto& hash = meta.no_workspace ? no_workspace_hash : scope.workspace_hash;
        if (accept && !accept(meta, hash)) return;
        if (!seen.emplace(hash, meta.id).second) return;
        const auto& stamp = meta.updated_at.empty() ? meta.created_at : meta.updated_at;
        candidates.push_back({&stamp, &meta, &hash});
        newest.push(stamp);
        if (newest.size() > limit) newest.pop();
    }

    // 修改时间为 modified 的文件,还有没有可能排进前 limit 条。
    bool may_rank(std::filesystem::file_time_type modified) const {
        return newest.size() < limit || utc_stamp_upper_bound(modified) >= newest.top();
    }
};

} // namespace

std::vector<RecentSession> SidebarMetadataCache::recent(
    const std::vector<SessionDirectoryScope>& scopes, std::size_t limit,
    const std::function<bool(const SessionMeta&, const std::string&)>& accept) {
    if (limit == 0) return {};
    // 候选记的是指向缓存条目的指针,所以整个查询期间一直拿着涉及到的目录的锁。
    // 按路径顺序依次加锁:两个同时进行的查询加锁顺序一致;read() 一次只拿一个
    // 目录的锁,不会和这里互相等。
    std::map<std::string, std::shared_ptr<Directory>> held;
    for (const auto& scope : scopes) held.emplace(scope.project_dir, nullptr);
    std::vector<std::unique_lock<std::mutex>> locks;
    locks.reserve(held.size());
    for (auto& [path, dir] : held) {
        dir = directory(path);
        locks.emplace_back(dir->mu);
    }
    // 还没读过(或读过之后变了)的 meta 文件。先不打开,见下面的补读。
    struct Unread {
        std::filesystem::file_time_type modified;
        std::uintmax_t size = 0;
        std::filesystem::path path;
        std::string name;
        Directory* directory = nullptr;
        const SessionDirectoryScope* scope = nullptr;
    };
    RecentSelection selection{limit, accept};
    std::vector<Unread> unread;
    std::set<std::string_view> visited;
    for (const auto& scope : scopes) {
        // 每个目录只处理一次:候选记的是指向缓存条目的指针,同一目录再处理一遍
        // 可能删掉条目。新条目插入 std::map 不会挪动已有节点。
        if (!visited.insert(scope.project_dir).second) continue;
        auto& dir = *held.at(scope.project_dir);
        if (!dir.index_loaded) {
            dir.index_loaded = true;
            if (dir.entries.empty()) load_index(scope.project_dir, dir);
        }
        auto& cache = dir.entries;
        std::set<std::string> present;
        std::error_code ec;
        std::filesystem::directory_iterator iterator(path_from_utf8(scope.project_dir), ec);
        if (ec) continue;
        for (const std::filesystem::directory_iterator end; iterator != end; iterator.increment(ec)) {
            const auto& file = *iterator;
            auto name = path_to_utf8(file.path().filename());
            if (!is_meta_filename(name)) continue;
            std::error_code file_ec;
            const auto modified = file.last_write_time(file_ec);
            if (file_ec) continue;
            const auto size = file.file_size(file_ec);
            if (file_ec) continue;
            present.insert(name);
            const auto found = cache.find(name);
            if (found != cache.end() && found->second.modified == modified && found->second.size == size) {
                selection.consider(found->second.meta, scope);
                continue;
            }
            if (found != cache.end()) cache.erase(found);
            dir.partial = true; // 这个文件下面不一定补读,见 Directory::partial
            unread.push_back({modified, size, file.path(), std::move(name), &dir, &scope});
        }
        // 枚举中途出错时只看到了一部分文件,不能据此删缓存。
        if (ec) continue;
        for (auto it = cache.begin(); it != cache.end();) {
            if (!present.count(it->first)) it = cache.erase(it);
            else ++it;
        }
    }
    // 补读:按文件修改时间从新到旧,读到剩下的文件不可能再排进前 limit 条为止。
    // 依据是 meta 的修改时间不会早于它里面记的 updated_at(写入 updated_at 的那一刻
    // 文件就被改了),所以修改时间比当前第 limit 名还旧的文件,内容只会更旧。
    // 这样冷启动时不必把几千个旧会话的 meta 全部解析一遍;没读的条目留给 read()。
    std::sort(unread.begin(), unread.end(), [](const Unread& a, const Unread& b) {
        return a.modified > b.modified;
    });
    for (auto& file : unread) {
        if (!selection.may_rank(file.modified)) break;
        std::string raw;
        auto meta = SessionStorage::read_meta(path_to_utf8(file.path), nullptr,
                                              index_dir_.empty() ? nullptr : &raw);
        const auto inserted = file.directory->entries.insert_or_assign(
            std::move(file.name), Entry{file.modified, file.size, std::move(meta), std::move(raw)});
        ++file.directory->unsaved;
        selection.consider(inserted.first->second.meta, *file.scope);
    }

    auto& candidates = selection.candidates;
    const auto keep = std::min(limit, candidates.size());
    std::partial_sort(candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(keep),
                      candidates.end(),
                      [](const RecentSelection::Candidate& a, const RecentSelection::Candidate& b) {
                          if (*a.stamp != *b.stamp) return *a.stamp > *b.stamp;
                          return a.meta->id > b.meta->id;
                      });
    std::vector<RecentSession> result;
    result.reserve(keep);
    for (std::size_t index = 0; index < keep; ++index) {
        result.push_back({*candidates[index].meta, *candidates[index].workspace_hash});
    }
    return result;
}

} // namespace acecode
