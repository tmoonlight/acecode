#pragma once

#include <cstdint>
#include <string>

namespace acecode {

// 本进程写过或删过某个项目目录里的会话 meta 时记一笔。
//
// 给「按目录缓存 meta、又不是每次都把每个目录重读一遍」的一方用
// (SidebarMetadataCache::read_scattered):本进程自己的改动(改名、归档、删除、
// 正在运行的会话更新)必须下一次读就看到,不能等轮到那个目录。别的进程的改动
// 不经过这里,靠轮流核对发现。
//
// 按目录名(projects 下面那一段 hash)记,不看前面的路径怎么写。
void note_session_directory_changed(const std::string& project_dir);

// 这个目录最近一次被本进程改动的序号;0 表示本进程没动过它。
std::uint64_t session_directory_change_stamp(const std::string& project_dir);

} // namespace acecode
