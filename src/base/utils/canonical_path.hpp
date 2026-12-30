#pragma once

#include <filesystem>
#include <string>
#include <system_error>

namespace acecode {

// 一个文件在磁盘上的位置:junction、符号链接、8.3 短名、不同大小写的写法都得到同一个结果。文件不必存在。
// 当键用(文件锁、读过的记录、撤销历史)和要按扩展名、所在文件夹判断能不能改的路径都从这里取,
// 不要直接用 std::filesystem::weakly_canonical:它先打开文件、再问系统这个文件现在叫什么,而存盘多半是把旧文件改名挪开、
// 换上新文件。换的动作落在这两步之间时,得到的是旧文件的去处(book.xlsx~RF20ae851.TMP、~WRL0001.tmp、
// N:\$Extend\$Deleted\…),不是要找的位置。
std::filesystem::path canonical_file_path(const std::filesystem::path& path, std::error_code& ec);

// canonical_file_path 的结果换成锁的键。文件正被换掉、名字一时查不到时,只能照调用方写的大小写给出位置,
// 所以 Windows 上锁不分大小写。区分大小写的目录里,只差大小写的两个文件共用一把锁,多等一会儿而已。
std::string file_lock_key(const std::string& canonical_path);

} // namespace acecode
