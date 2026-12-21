#pragma once

#include "skill_metadata.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace acecode {

// 技能多的时候,慢的不是「走一遍目录」,而是每次都把每个 SKILL.md 打开、读头部、
// 解析一遍,而且一次模型请求、一次斜杠菜单要这样做好几遍。这里有两层省法,都不
// 改变「磁盘上改了技能,下一次读就能看到」:
//
// 1. 解析缓存(进程级):同一个 SKILL.md 的修改时间和大小都没变,就用上次解析的
//    结果,不再打开文件。目录照常枚举,新增、删除、改动都当场发现。
// 2. 扫描作用域(线程级):作用域存活期间,同一个扫描根只走一遍目录。一段代码里
//    连续几次 list() / find() 看到的是同一份目录状态。

// SKILL.md 的(修改时间, 大小),目录枚举时顺手拿到。
struct SkillFileStamp {
    std::filesystem::file_time_type modified{};
    std::uintmax_t size = 0;
};

// 与 load_skill_from_dir 结果相同;命中缓存时不访问文件内容。
std::optional<SkillMetadata> load_skill_cached(const std::filesystem::path& dir,
                                               const std::filesystem::path& scan_root,
                                               const SkillFileStamp& stamp);

// 调用方没有枚举过目录(插件技能:目录来自插件清单)时用:先取一次文件属性。
std::optional<SkillMetadata> load_skill_cached(const std::filesystem::path& dir,
                                               const std::filesystem::path& scan_root);

// 一个扫描根完整走完之后调用:seen 是这次见到的全部 SKILL.md(UTF-8 路径),
// 缓存里这个根下面其余的条目对应的文件已经不在了,丢掉。
void retain_cached_skills(const std::filesystem::path& scan_root,
                          const std::unordered_set<std::string>& seen);

// 累计实际打开并解析 SKILL.md 的次数、累计走目录的次数。给测试和诊断看。
std::uint64_t skill_file_parse_count();
std::uint64_t skill_root_walk_count();
void note_skill_root_walk();

// 清空解析缓存。只给测试用:产品代码不需要,文件变了缓存自己会认出来。
void clear_skill_parse_cache();

// 存活期间,本线程上每个扫描根只走一遍目录。可以嵌套,里层沿用外层的结果。
// 只在一小段同步代码里用(组一次请求、答一次接口),不要跨越等待用户或模型的地方。
class SkillScanScope {
public:
    SkillScanScope();
    ~SkillScanScope();
    SkillScanScope(const SkillScanScope&) = delete;
    SkillScanScope& operator=(const SkillScanScope&) = delete;

    // 以下给 SkillRegistry 用。key 由调用方定:扫描根路径,或插件目录的作用域。
    static SkillScanScope* current();
    const std::vector<SkillMetadata>* find(const std::string& key) const;
    const std::vector<SkillMetadata>& store(std::string key, std::vector<SkillMetadata> skills);

private:
    SkillScanScope* outer_ = nullptr;
    std::unordered_map<std::string, std::vector<SkillMetadata>> results_;
};

} // namespace acecode
