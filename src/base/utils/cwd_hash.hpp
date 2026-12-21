#pragma once

// 把 cwd 路径映射成 16 位十六进制 hash,作为 .acecode/projects/<hash>/ 目录名。
//
// 抽出独立 util 是因为 desktop 的 workspace_registry 与 daemon 的 SessionStorage
// 必须用同一份算法 — 否则同一目录两边算出不同 hash,会出现"daemon 写了 sessions
// 到 abc123/,desktop 找不到该 workspace"的诡异错位。
//
// 算法不变(FNV-1a 64bit),前置规范化:
//   1) 若路径实际存在,先 weakly_canonical,把 C:/... 与 junction/subst 后的
//      N:/... 归到同一个真实目录 identity
//   2) 反斜杠→正斜杠 + 全部小写(Windows 大小写不敏感文件系统)+ 去尾斜杠。
// SessionStorage::compute_project_hash 委托到这里。

#include <optional>
#include <string>

namespace acecode {

// 给定任意 cwd 字符串,返回 hash 前参与计算的规范化路径。线程安全。
std::string normalize_cwd_for_hash(const std::string& cwd);

// 给定任意 cwd 字符串,返回 16 字符小写十六进制 hash。线程安全。
// 会访问文件系统(第 1 步);路径在连不上的网络位置时,这一次调用可能卡几十秒。
std::string compute_cwd_hash(const std::string& cwd);

// 跳过第 1 步、完全不访问文件系统的 hash。路径不存在或连不上时,
// compute_cwd_hash 得到的就是这个值;给不能被磁盘拖住的调用方在探测超时后用。
std::string compute_cwd_hash_unresolved(const std::string& cwd);

// 目录确实存在、路径已经按文件系统解析过时才返回 hash(与 compute_cwd_hash 的结果
// 相同),否则返回空。只有这种结果可以长期记住:不存在的路径算出来的是未解析形态
// 的 hash,等目录建出来、而它的上级又是 junction / subst / 映射盘时,结果会变。
std::optional<std::string> compute_cwd_hash_if_resolved(const std::string& cwd);

} // namespace acecode
